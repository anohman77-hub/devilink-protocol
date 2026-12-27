/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
#include "radio.h"

#include <string.h>

#include "cc1101.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "radio_chips.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

/* The RMT has to hold a whole frame before it starts (RADIO_ASYNC_SYMBOLS_MAX):
 * by DMA where the chip has it, or in the ESP32's own 8 x 64 symbols. */
#if CONFIG_DEVILINK_TX_ALLOWED && (SOC_RMT_SUPPORT_DMA || CONFIG_IDF_TARGET_ESP32)
#define HAVE_ASYNC          1
#include "driver/rmt_tx.h"
#include "esp_private/gpio.h"       /* gpio_matrix_output */
#include "soc/gpio_sig_map.h"
#endif

static const char *TAG = "radio";

/*
 * FSK polarity: XOR between the bytes the CC1101 sees and the bytes on air.
 * The CC1101's tone mapping is the inverse of Z-Wave's. Applied to the sync
 * word, every received byte and the transmit buffer.
 */
#define AIR_XOR             0xFF

/* cc1101-zwave-phy.md, section 5. A 26 MHz crystal is assumed: every
 * frequency value scales with it, so check the module. */
static const uint8_t s_phy_r2[][2] = {
    /* these decide whether you are on the air correctly */
    { 0x0D, 0x21 },  /* FREQ2    868.42 MHz                          */
    { 0x0E, 0x66 },  /* FREQ1                                        */
    { 0x0F, 0x99 },  /* FREQ0                                        */
    { 0x10, 0xAA },  /* MDMCFG4  CHANBW 135.4 kHz, DRATE_E=10        */
    { 0x11, 0x93 },  /* MDMCFG3  DRATE_M=147 -> 39970 bps            */
    { 0x12, 0x02 },  /* MDMCFG2  2-FSK, 16/16 sync (TX sets 0x00)    */
    { 0x15, 0x35 },  /* DEVIATN  +-20.6 kHz                          */
    { 0x08, 0x02 },  /* PKTCTRL0 no whitening/CRC, infinite (RX)     */
    { 0x07, 0x00 },  /* PKTCTRL1 no address check, no status append  */
    { 0x06, 0xFF },  /* PKTLEN   set per transmit                    */
    /* sync = last preamble byte + SOF, so the FIFO starts at the home id */
    { 0x04, 0x55 ^ AIR_XOR },  /* SYNC1                              */
    { 0x05, 0xF0 ^ AIR_XOR },  /* SYNC0                              */
    /* front end / housekeeping */
    { 0x02, 0x2E },  /* IOCFG0   GDO0 3-state: unused, or the async input */
    { 0x0B, 0x06 },  /* FSCTRL1  IF 152 kHz                          */
    { 0x0C, 0x00 },  /* FSCTRL0                                      */
    { 0x13, 0x22 },  /* MDMCFG1                                      */
    { 0x14, 0xF8 },  /* MDMCFG0                                      */
    { 0x0A, 0x00 },  /* CHANNR                                       */
    /* No automatic calibration: its 0.7 ms would sit between a received frame
     * and our ACK. radio_rx_poll() calibrates while idle instead. */
    { 0x18, 0x08 },  /* MCSM0    manual calibration, PO_TIMEOUT 64   */
    { 0x17, 0x30 },  /* MCSM1    IDLE after RX and TX                */
    { 0x03, 0x47 },  /* FIFOTHR                                      */
    { 0x22, 0x10 },  /* FREND0   PA index 0                          */
    { 0x21, 0x56 },  /* FREND1                                       */
    { 0x23, 0xE9 },  /* FSCAL3                                       */
    { 0x24, 0x2A },  /* FSCAL2                                       */
    { 0x25, 0x00 },  /* FSCAL1                                       */
    { 0x26, 0x1F },  /* FSCAL0                                       */
    { 0x2C, 0x81 },  /* TEST2                                        */
    { 0x2D, 0x35 },  /* TEST1                                        */
    { 0x2E, 0x09 },  /* TEST0                                        */
    /* receive tuning */
    { 0x19, 0x16 },  /* FOCCFG                                       */
    { 0x1A, 0x6C },  /* BSCFG                                        */
    { 0x1B, 0x44 },  /* AGCCTRL2 AGC target 36 dB, one step above SmartRF's */
    { 0x1C, 0x40 },  /* AGCCTRL1                                     */
    { 0x1D, 0x91 },  /* AGCCTRL0                                     */
};

#define MDMCFG2_RX          0x02
#define PKTCTRL0_RX         0x02    /* infinite length */
#define MDMCFG4_1X          0xAA    /* DRATE_E 10 under the RX filter's bits */
#define MDMCFG3_1X          0x93    /* 39,970.4 bps */

/* A byte at 39,970 bps, and the slack given before a frame's tail is read:
 * past the chip's last FIFO write, so the errata's last-byte rule holds
 * without leaving a byte behind. */
#define RX_BYTE_US          200
#define RX_QUIET_SLACK_US   150
/* Bytes in the FIFO before the first read, so that the length byte (offset 7)
 * is in and is not the last one, which the chip may still be writing. */
#define RX_HEAD             9
/* 64 bytes at 40 kbps take 12.8 ms: after 30 ms of silence the sender is gone. */
#define RX_STALL_US         30000

#define RSSI_PEAK_US        (10 * 1000 * 1000)
/* TI suggests calibrating every few minutes or after a temperature change. */
#define CAL_INTERVAL_US     (4 * 60 * 1000 * 1000LL)

static radio_config_t    s_cfg;
static bool              s_present;
static volatile bool     s_tx_on;
static SemaphoreHandle_t s_lock;            /* one call's SPI sequence */
static portMUX_TYPE      s_status_lock = portMUX_INITIALIZER_UNLOCKED;
static radio_status_t    s_status;

/* Receive state, owned by the one task that polls and transmits. */
static radio_frame_t s_rx;
static size_t        s_have;                /* bytes read of the frame coming in */
static size_t        s_want;                /* its length, 0 = not known yet */
static int64_t       s_seen_us;             /* its first byte was seen, 0 = no frame */
static int64_t       s_last_progress;
static int64_t       s_quiet_until;         /* no SPI before this */
static int64_t       s_end_us;              /* when its last byte is in */
static int           s_mdmcfg4 = MDMCFG4_1X;    /* as the chip holds them, -1 unknown */
static int           s_mdmcfg3 = MDMCFG3_1X;
static int           s_peak = -128;
static int64_t       s_peak_until;
static int64_t       s_cal_due;

static uint8_t checksum(const uint8_t *data, size_t len)
{
    uint8_t c = RADIO_CKS_SEED;
    for (size_t i = 0; i < len; i++) {
        c ^= data[i];
    }
    return c;
}

void radio_get_status(radio_status_t *out)
{
    taskENTER_CRITICAL(&s_status_lock);
    *out = s_status;
    taskEXIT_CRITICAL(&s_status_lock);
    out->tx_enabled = s_tx_on;
}

/* The data rate's two registers, each written only when it changes. A failed
 * write leaves it unknown, so the next call writes it again. */
static esp_err_t set_rate(int mdmcfg4, int mdmcfg3)
{
    if (s_mdmcfg4 != mdmcfg4) {
        s_mdmcfg4 = -1;
        ESP_RETURN_ON_ERROR(cc1101_write_reg(CC1101_MDMCFG4, (uint8_t)mdmcfg4), TAG, "MDMCFG4");
        s_mdmcfg4 = mdmcfg4;
    }
    if (s_mdmcfg3 != mdmcfg3) {
        s_mdmcfg3 = -1;
        ESP_RETURN_ON_ERROR(cc1101_write_reg(CC1101_MDMCFG3, (uint8_t)mdmcfg3), TAG, "MDMCFG3");
        s_mdmcfg3 = mdmcfg3;
    }
    return ESP_OK;
}

static esp_err_t enter_rx(void)
{
    ESP_RETURN_ON_ERROR(cc1101_strobe(CC1101_SIDLE), TAG, "SIDLE");
    ESP_RETURN_ON_ERROR(cc1101_write_reg(CC1101_MDMCFG2, MDMCFG2_RX), TAG, "MDMCFG2");
    ESP_RETURN_ON_ERROR(cc1101_write_reg(CC1101_PKTCTRL0, PKTCTRL0_RX), TAG, "PKTCTRL0");
    ESP_RETURN_ON_ERROR(set_rate(MDMCFG4_1X, MDMCFG3_1X), TAG, "rate");
    ESP_RETURN_ON_ERROR(cc1101_strobe(CC1101_SFRX), TAG, "SFRX");
    s_have = 0;
    s_want = 0;
    s_seen_us = 0;
    s_quiet_until = 0;
    s_end_us = 0;
    return cc1101_strobe(CC1101_SRX);
}

static esp_err_t wait_idle(int64_t timeout_us)
{
    int64_t deadline = esp_timer_get_time() + timeout_us;
    uint8_t state = 0;
    while (1) {
        ESP_RETURN_ON_ERROR(cc1101_read_status(CC1101_MARCSTATE, &state), TAG, "MARCSTATE");
        if ((state & 0x1F) == CC1101_STATE_IDLE) {
            return ESP_OK;
        }
        if (esp_timer_get_time() > deadline) {
            ESP_LOGE(TAG, "stuck in MARCSTATE 0x%02x", state);
            return ESP_ERR_TIMEOUT;
        }
        esp_rom_delay_us(50);
    }
}

/* From any state to IDLE, calibrated. ~0.7 ms. */
static esp_err_t calibrate(void)
{
    ESP_RETURN_ON_ERROR(cc1101_strobe(CC1101_SIDLE), TAG, "SIDLE");
    ESP_RETURN_ON_ERROR(cc1101_strobe(CC1101_SCAL), TAG, "SCAL");
    ESP_RETURN_ON_ERROR(wait_idle(5000), TAG, "SCAL");
    s_cal_due = esp_timer_get_time() + CAL_INTERVAL_US;
    return ESP_OK;
}

esp_err_t radio_init(const radio_config_t *cfg)
{
    s_cfg = *cfg;
    s_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock, ESP_ERR_NO_MEM, TAG, "mutex");

    /* No DMA: no access exceeds one 64-byte FIFO. Through the GPIO matrix even
     * where the pins have a direct path, so that the MOSI pin can change hands
     * for asynchronous transmit (tx_async). */
    spi_bus_config_t bus = {
        .mosi_io_num   = cfg->pin_mosi,
        .miso_io_num   = cfg->three_wire ? -1 : cfg->pin_miso,
        .sclk_io_num   = cfg->pin_sclk,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .flags         = SPICOMMON_BUSFLAG_GPIO_PINS,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(cfg->spi_host, &bus, SPI_DMA_DISABLED), TAG,
                        "SPI bus");
    if (cfg->three_wire) {
        /* Undriven, the shared data line must read 0xFF: that is how a missing
         * module is told apart from a CC1101 (cc1101_init's VERSION check). */
        gpio_pullup_en(cfg->pin_mosi);
    }

    cc1101_config_t chip = {
        .host       = cfg->spi_host,
        .pin_cs     = cfg->pin_cs,
        .pin_miso   = cfg->three_wire ? GPIO_NUM_NC : cfg->pin_miso,
        .three_wire = cfg->three_wire,
        .clock_hz   = cfg->spi_hz,
    };
    uint8_t pn = 0, ver = 0;
    esp_err_t err = cc1101_init(&chip, &pn, &ver);
    if (err != ESP_OK) {
        return err;
    }

    /* Every register is read back: in 3-wire mode SO drives the shared line
     * during each write, and one that didn't take should show up here, not as
     * a radio that silently hears nothing. */
    const size_t n = sizeof(s_phy_r2) / sizeof(s_phy_r2[0]);
    int wrong = 0;
    for (size_t i = 0; i < n; i++) {
        ESP_RETURN_ON_ERROR(cc1101_write_reg(s_phy_r2[i][0], s_phy_r2[i][1]), TAG,
                            "reg 0x%02x", s_phy_r2[i][0]);
    }
    for (size_t i = 0; i < n; i++) {
        uint8_t v = 0;
        ESP_RETURN_ON_ERROR(cc1101_read_reg(s_phy_r2[i][0], &v), TAG, "read back");
        if (v != s_phy_r2[i][1]) {
            ESP_LOGE(TAG, "reg 0x%02x reads 0x%02x, wrote 0x%02x", s_phy_r2[i][0], v,
                     s_phy_r2[i][1]);
            wrong++;
        }
    }
    ESP_RETURN_ON_FALSE(!wrong, ESP_ERR_INVALID_RESPONSE, TAG,
                        "%d registers wrong: check the wiring, or lower the SPI clock", wrong);
    ESP_RETURN_ON_ERROR(calibrate(), TAG, "calibrate");
    ESP_RETURN_ON_ERROR(enter_rx(), TAG, "RX");

    taskENTER_CRITICAL(&s_status_lock);
    s_status.present = true;
    s_status.partnum = pn;
    s_status.version = ver;
    s_status.rssi_peak_dbm = -128;
    taskEXIT_CRITICAL(&s_status_lock);
    s_present = true;
    ESP_LOGI(TAG, "receiving on 868.42 MHz, 40 kbps 2-FSK; transmit is off");
    return ESP_OK;
}

int radio_rssi_dbm(void)
{
    uint8_t raw = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = cc1101_read_status(CC1101_RSSI, &raw);
    xSemaphoreGive(s_lock);
    return err == ESP_OK ? cc1101_rssi_dbm(raw) : 0;
}

bool radio_rx_busy(void)
{
    return s_seen_us != 0;
}

/* Between frames: the strongest RSSI of each 10 s, for the status. */
static void track_peak(int64_t now)
{
    uint8_t raw;
    if (cc1101_read_status(CC1101_RSSI, &raw) == ESP_OK) {
        int dbm = cc1101_rssi_dbm(raw);
        if (dbm > s_peak) {
            s_peak = dbm;
        }
    }
    if (now > s_peak_until) {
        taskENTER_CRITICAL(&s_status_lock);
        s_status.rssi_peak_dbm = (int8_t)s_peak;
        taskEXIT_CRITICAL(&s_status_lock);
        s_peak = -128;
        s_peak_until = now + RSSI_PEAK_US;
    }
}

/* The next `n` bytes out of the FIFO into the frame. */
static bool take(size_t n)
{
    if (n > sizeof(s_rx.data) - s_have) {
        n = sizeof(s_rx.data) - s_have;
    }
    if (!n || cc1101_read_fifo(&s_rx.data[s_have], n) != ESP_OK) {
        return false;
    }
    for (size_t i = s_have; i < s_have + n; i++) {
        s_rx.data[i] ^= AIR_XOR;
    }
    s_have += n;
    s_last_progress = esp_timer_get_time();
    return true;
}

/*
 * The SPI bus stays quiet while a frame arrives, because traffic on it flips
 * bits (cc1101-zwave-phy.md, section 3): the first poll that sees a byte reads
 * the RSSI and the frequency offset and nothing else, then nothing happens
 * until RX_HEAD bytes are in, which are read in one go with the length byte,
 * and nothing again until the frame's computed end, when the rest is read.
 *
 * The chip is in infinite-length mode and keeps filling the FIFO with noise
 * after the frame, which enter_rx() flushes. A frame is at most 64 bytes, so
 * all of it fits the FIFO. By the CC1101 errata, the last byte in the FIFO is
 * never read while the chip may still be writing it.
 */
bool radio_rx_poll(radio_frame_t *f)
{
    if (!s_present) {
        return false;
    }
    int64_t now = esp_timer_get_time();
    if (now < s_quiet_until) {
        return false;                           /* mid-frame: hands off the bus */
    }
    bool done = false, restart = false, noise = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);

    uint8_t rxb = 0;
    if (cc1101_fifo_bytes(CC1101_RXBYTES, &rxb) != ESP_OK || (rxb & 0x80)) {
        restart = true;                         /* overflow, or no sane answer */
    } else if (!s_seen_us) {
        size_t avail = rxb & 0x7F;
        if (!avail) {
            track_peak(now);
        } else {
            /* A frame's first sight: the RSSI and the offset are its own now. */
            uint8_t raw = 0;
            cc1101_read_status(CC1101_RSSI, &raw);
            s_rx.rssi_dbm = (int8_t)cc1101_rssi_dbm(raw);
            cc1101_read_status(CC1101_FREQEST, &raw);
            s_rx.freqest = (int8_t)raw;
            s_seen_us = s_last_progress = now;
            if (avail < RX_HEAD) {
                s_quiet_until = now + (int64_t)(RX_HEAD - avail) * RX_BYTE_US + RX_QUIET_SLACK_US;
            }
        }
    } else {
        size_t avail = rxb & 0x7F;
        if (!s_want && avail >= RX_HEAD && take(avail - 1)) {
            s_want = s_rx.data[7];
            if (s_want < RADIO_FRAME_MIN || s_want > RADIO_FRAME_MAX) {
                /* A 16-bit sync word matches noise every few seconds, and the
                 * "length" is then a random byte. */
                noise = restart = true;
            } else {
                size_t in = s_have + 1;         /* one is left in the FIFO */
                s_end_us = s_last_progress +
                           (int64_t)(s_want > in ? s_want - in : 0) * RX_BYTE_US;
                s_quiet_until = s_want > s_have ? s_end_us + RX_QUIET_SLACK_US : 0;
            }
        } else if (s_want && s_have + avail >= s_want) {
            take(s_want - s_have);
        }
        if (!restart && s_want && s_have >= s_want) {
            s_rx.len = (uint8_t)s_want;
            s_rx.cks_ok = checksum(s_rx.data, s_want - 1) == s_rx.data[s_want - 1];
            s_rx.repaired = false;
            s_rx.end_us = s_end_us;
            done = restart = true;
        } else if (now - s_last_progress > RX_STALL_US) {
            restart = true;
        }
    }

    if (restart) {
        enter_rx();
    } else if (!s_seen_us && now > s_cal_due) {
        calibrate();
        enter_rx();
    }
    xSemaphoreGive(s_lock);

    if (done || noise) {
        taskENTER_CRITICAL(&s_status_lock);
        s_status.noise_syncs += noise;
        s_status.frames_ok += done && s_rx.cks_ok;
        s_status.frames_bad += done && !s_rx.cks_ok;
        taskEXIT_CRITICAL(&s_status_lock);
    }
    if (done) {
        *f = s_rx;
    }
    return done;
}

/* ---- transmit ------------------------------------------------------------ */

bool radio_tx_enabled(void)
{
    return s_tx_on;
}

#if CONFIG_DEVILINK_TX_ALLOWED

#define MDMCFG2_TX          0x00    /* no preamble or sync from the chip */
#define PKTCTRL0_TX         0x00    /* fixed length, PKTLEN = bytes loaded */
#define TX_TIMEOUT_US       30000   /* the longest frame takes 15 ms */
#define PREAMBLE            10      /* bytes of 0x55: G.9959's minimum at R2 */
#define SOF                 0xF0

/* 5x oversampled: DRATE_E 12, DRATE_M 248 = 199,951.2 Bd. */
#define MDMCFG4_5X          0xAC
#define MDMCFG3_5X          0xF8
#define CHIPS_5X            5
/* A byte's time: 8 bits at 39,970.4 bps, 8 chips at 199,951.2 Bd. */
#define BYTE_NS_1X          200150
#define BYTE_NS_5X          40010
/* PKTLEN can't hold more than 255, so a longer packet starts in infinite
 * length with PKTLEN = length mod 256, and goes to fixed length once fewer
 * than 256 bytes are left (the datasheet's way). Switched with 250 left: a
 * few bytes past the byte counter's last wrap, and 10 ms before the end. */
#define PKT_SWITCH_LEFT     250
/* On air for less than its length by this much: a frame cut short. */
#define TX_SHORT_SLACK_US   1000

static uint8_t s_chips[(PREAMBLE + 1 + RADIO_FRAME_MAX) * CHIPS_5X];

esp_err_t radio_set_pa(uint8_t pa)
{
    ESP_RETURN_ON_FALSE(s_present, ESP_ERR_INVALID_STATE, TAG, "no radio");
    const uint8_t table[8] = { pa };
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = cc1101_write_patable(table, sizeof(table));
    xSemaphoreGive(s_lock);
    return err;
}

static void count_tx(bool failed)
{
    taskENTER_CRITICAL(&s_status_lock);
    s_status.tx_frames++;
    s_status.tx_errors += failed;
    taskEXIT_CRITICAL(&s_status_lock);
}

/*
 * One frame through the FIFO: `buf`, `n` bytes as they go on air, at the
 * plain rate or 5x. With s_lock held.
 *
 * `*broken` is set when it was on air but not as loaded. That is a lost copy,
 * for the MAC's retry, not an error.
 */
static esp_err_t tx_fifo(const uint8_t *buf, size_t n, bool x5, const char **broken)
{
    const uint8_t *out = buf;
    size_t total = n;
    if (x5) {
        radio_chips5(buf, n, s_chips);
        out = s_chips;
        total = n * CHIPS_5X;
    }
    bool fixed = total <= 255;
    esp_err_t err = cc1101_strobe(CC1101_SIDLE);
    if (err == ESP_OK) err = x5 ? set_rate(MDMCFG4_5X, MDMCFG3_5X)
                                : set_rate(MDMCFG4_1X, MDMCFG3_1X);
    if (err == ESP_OK) err = cc1101_write_reg(CC1101_MDMCFG2, MDMCFG2_TX);
    if (err == ESP_OK) err = cc1101_write_reg(CC1101_PKTCTRL0,
                                              fixed ? PKTCTRL0_TX : PKTCTRL0_RX);  /* : infinite */
    if (err == ESP_OK) err = cc1101_write_reg(CC1101_PKTLEN, (uint8_t)(total % 256));
    if (err == ESP_OK) err = cc1101_strobe(CC1101_SFTX);
    /* Load what fits the 64-byte FIFO, start, and top it up as it drains: at
     * 5x a byte leaves every 40 us, so a full FIFO lasts 2.56 ms. */
    size_t sent = total < CC1101_FIFO_SIZE ? total : CC1101_FIFO_SIZE;
    if (err == ESP_OK) err = cc1101_write_fifo(out, sent);
    if (err == ESP_OK) err = cc1101_strobe(CC1101_STX);
    int64_t start = esp_timer_get_time();
    int64_t deadline = start + TX_TIMEOUT_US;
    while (err == ESP_OK && !*broken && (sent < total || !fixed)) {
        uint8_t txb = 0;
        esp_err_t r = cc1101_fifo_bytes(CC1101_TXBYTES, &txb);
        if (r == ESP_ERR_INVALID_RESPONSE) {
            /* it changed under every pair of reads: again, until the deadline */
        } else if (r != ESP_OK) {
            err = r;
        } else if (txb & 0x80) {
            *broken = "TX FIFO underflow";
        } else {
            size_t in_fifo = txb & 0x7F;
            if (!fixed && total - (sent - in_fifo) <= PKT_SWITCH_LEFT) {
                err = cc1101_write_reg(CC1101_PKTCTRL0, PKTCTRL0_TX);
                fixed = err == ESP_OK;
            }
            if (err == ESP_OK && sent < total && in_fifo < CC1101_FIFO_SIZE) {
                size_t room = CC1101_FIFO_SIZE - in_fifo;
                size_t k = total - sent < room ? total - sent : room;
                err = cc1101_write_fifo(out + sent, k);
                sent += k;
            }
        }
        if (err == ESP_OK && !*broken && esp_timer_get_time() > deadline) {
            err = ESP_ERR_TIMEOUT;
        }
    }
    /* MCSM1 returns the chip to IDLE when the last byte is out. */
    if (err == ESP_OK && !*broken) err = wait_idle(TX_TIMEOUT_US);
    int64_t on_air = esp_timer_get_time() - start;
    int64_t expect = (int64_t)total * (x5 ? BYTE_NS_5X : BYTE_NS_1X) / 1000;
    if (err == ESP_OK && !*broken && on_air < expect - TX_SHORT_SLACK_US) {
        *broken = "cut short";
    }
    if (err != ESP_OK || *broken) {
        cc1101_strobe(CC1101_SIDLE);
        cc1101_strobe(CC1101_SFTX);
    }
    return err;
}

#if HAVE_ASYNC

/* PKTCTRL0 asynchronous serial: GDO0 is the TX data input (datasheet 27.1). */
#define PKTCTRL0_ASYNC      0x32
/* GDO0's settings: high impedance, and held at 0 or 1 for the wiring test. */
#define IOCFG0_3STATE       0x2E
#define IOCFG0_HELD_0       0x2F
#define IOCFG0_HELD_1       0x6F
/* RMT ticks of 0.1 us: a bit is 250, exactly 25 us = 40,000 bps. */
#define ASYNC_RES_HZ        10000000
#define ASYNC_BIT_TICKS     250
#define ASYNC_BIT_US        25
/* Before the preamble, a constant level while the chip goes from IDLE to TX
 * (75 us without calibration), so that all of the preamble is on air. */
#define ASYNC_LEAD_US       150
#define ASYNC_LEAD_TICKS    (ASYNC_LEAD_US * (ASYNC_RES_HZ / 1000000))
#define ASYNC_DONE_SLACK_MS 5
/* 10 kohm against the ~45 kohm internal pull settles well within this. */
#define LINK_SETTLE_US      20

static bool                 s_async_ok;
static bool                 s_async_tried;
static rmt_channel_handle_t s_rmt;
static rmt_encoder_handle_t s_copy;
/* When GDO0 shares the MOSI pin: the pin's output signal under SPI and under
 * the RMT. The pin changes hands through the GPIO matrix alone. */
static bool                 s_shared;
static int                  s_gdo0_pin;
static uint32_t             s_spi_sig = SIG_GPIO_OUT_IDX;
static uint32_t             s_rmt_sig = SIG_GPIO_OUT_IDX;
static uint32_t             s_syms[RADIO_ASYNC_SYMBOLS_MAX];

static void pin_to(uint32_t sig)
{
    if (s_shared) {
        gpio_matrix_output(s_cfg.pin_mosi, sig, false, false);
    }
}

/* GDO0 held as `iocfg0` says, and the pin released to `pull` alone: 1 or 0 if
 * eight reads agree, else -1. */
static int read_gdo0_held(uint8_t iocfg0, gpio_pull_mode_t pull)
{
    pin_to(s_spi_sig);
    if (cc1101_write_reg(CC1101_IOCFG0, iocfg0) != ESP_OK) {
        return -1;
    }
    gpio_set_pull_mode(s_gdo0_pin, pull);
    gpio_output_disable(s_gdo0_pin);
    int ones = 0;
    esp_rom_delay_us(LINK_SETTLE_US);
    for (int i = 0; i < 8; i++) {
        ones += gpio_get_level(s_gdo0_pin);
        esp_rom_delay_us(2);
    }
    return ones == 8 ? 1 : ones == 0 ? 0 : -1;
}

/*
 * Is GDO0 wired where the configuration says? GDO0 held at 1 against the
 * pull-down, then at 0 against the pull-up: wired, the pin reads GDO0 (also
 * through 10 kohm); not wired, it reads the pulls. Afterwards the chip must
 * still answer.
 */
static bool gdo0_wired(uint8_t version)
{
    gpio_input_enable(s_gdo0_pin);
    int hi = read_gdo0_held(IOCFG0_HELD_1, GPIO_PULLDOWN_ONLY);
    int lo = read_gdo0_held(IOCFG0_HELD_0, GPIO_PULLUP_ONLY);
    pin_to(s_spi_sig);
    gpio_set_pull_mode(s_gdo0_pin, s_shared && s_cfg.three_wire ? GPIO_PULLUP_ONLY
                                                                : GPIO_FLOATING);
    uint8_t iocfg0 = 0, ver = 0;
    cc1101_write_reg(CC1101_IOCFG0, IOCFG0_3STATE);
    cc1101_read_reg(CC1101_IOCFG0, &iocfg0);
    cc1101_read_status(CC1101_VERSION, &ver);
    if (iocfg0 != IOCFG0_3STATE || ver != version) {
        ESP_LOGE(TAG, "GDO0 test: the chip stopped answering");
        return false;
    }
    if (hi != 1 || lo != 0) {
        ESP_LOGE(TAG, "GDO0 is not connected to GPIO%d (it reads %d with GDO0 at 1, %d at 0)",
                 s_gdo0_pin, hi, lo);
        return false;
    }
    return true;
}

/*
 * The RMT channel: 0.1 us ticks and a buffer that holds a whole frame, encoded
 * before it starts, so nothing the CPU does can touch the bits.
 */
static esp_err_t async_setup(void)
{
    _Static_assert(sizeof(rmt_symbol_word_t) == sizeof(uint32_t), "RMT symbol size");
    rmt_symbol_word_t w = { .duration0 = 1234, .level0 = 1, .duration1 = 32767, .level1 = 0 };
    ESP_RETURN_ON_FALSE(w.val == RADIO_SYM(1234, 1, 32767, 0), ESP_ERR_INVALID_STATE, TAG,
                        "rmt_symbol_word_t isn't RADIO_SYM's layout");
    s_shared = s_cfg.pin_gdo0 < 0;
    s_gdo0_pin = s_shared ? s_cfg.pin_mosi : s_cfg.pin_gdo0;
    gpio_io_config_t io = { 0 };
    if (s_shared) {
        ESP_RETURN_ON_ERROR(gpio_get_io_config(s_gdo0_pin, &io), TAG, "MOSI pin");
        ESP_RETURN_ON_FALSE(io.sig_out < SIG_GPIO_OUT_IDX, ESP_ERR_INVALID_STATE, TAG,
                            "GPIO%d isn't driven by the SPI", s_gdo0_pin);
        s_spi_sig = io.sig_out;
    }
    uint8_t version = 0, after = 0;
    ESP_RETURN_ON_ERROR(cc1101_read_status(CC1101_VERSION, &version), TAG, "VERSION");
    if (!gdo0_wired(version)) {
        return ESP_ERR_NOT_FOUND;
    }

    rmt_tx_channel_config_t ch = {
        .gpio_num          = s_gdo0_pin,
        .clk_src           = RMT_CLK_SRC_DEFAULT,
        .resolution_hz     = ASYNC_RES_HZ,
        .mem_block_symbols = RADIO_ASYNC_SYMBOLS_MAX,
        .trans_queue_depth = 1,
#if SOC_RMT_SUPPORT_DMA
        .flags.with_dma    = true,
#endif
    };
    esp_err_t err = rmt_new_tx_channel(&ch, &s_rmt);
    if (s_shared) {
        /* Creating the channel gave it the pin (and the driver warns that the
         * pin is in use): note its signal, then the pin goes back to SPI. */
        if (err == ESP_OK) {
            gpio_get_io_config(s_gdo0_pin, &io);
            s_rmt_sig = io.sig_out;
        }
        pin_to(s_spi_sig);
    }
    ESP_RETURN_ON_ERROR(err, TAG, "RMT channel");
    ESP_RETURN_ON_FALSE(!s_shared || (s_rmt_sig < SIG_GPIO_OUT_IDX && s_rmt_sig != s_spi_sig),
                        ESP_ERR_INVALID_STATE, TAG, "GPIO%d isn't driven by the RMT", s_gdo0_pin);
    rmt_copy_encoder_config_t enc = { };
    ESP_RETURN_ON_ERROR(rmt_new_copy_encoder(&enc, &s_copy), TAG, "RMT encoder");
    ESP_RETURN_ON_ERROR(rmt_enable(s_rmt), TAG, "RMT enable");
    ESP_RETURN_ON_ERROR(cc1101_read_status(CC1101_VERSION, &after), TAG, "VERSION");
    ESP_RETURN_ON_FALSE(after == version, ESP_ERR_INVALID_RESPONSE, TAG,
                        "VERSION reads 0x%02x after the RMT's setup", after);
    return ESP_OK;
}

/*
 * One frame asynchronously: `buf`, `n` bytes as they go on air. With s_lock
 * held. The rate registers are 5x's: here they only set how often the
 * modulator samples GDO0 (8 x 199,951 Bd), so edges land within 0.6 us.
 */
static esp_err_t tx_async(const uint8_t *buf, size_t n, const char **broken)
{
    int last = 0;
    /* One short of the RMT's buffer: the driver's end marker goes in too, and
     * all of it must be encoded before the RMT starts. */
    size_t ns = radio_async_symbols(buf, n, ASYNC_LEAD_TICKS, ASYNC_BIT_TICKS, s_syms,
                                    RADIO_ASYNC_SYMBOLS_MAX - 1, &last);
    int64_t expect = ASYNC_LEAD_US + (int64_t)n * 8 * ASYNC_BIT_US;
    esp_err_t err = ns ? cc1101_strobe(CC1101_SIDLE) : ESP_ERR_INVALID_SIZE;
    if (err == ESP_OK) err = set_rate(MDMCFG4_5X, MDMCFG3_5X);
    if (err == ESP_OK) err = cc1101_write_reg(CC1101_MDMCFG2, MDMCFG2_TX);
    if (err == ESP_OK) err = cc1101_write_reg(CC1101_PKTCTRL0, PKTCTRL0_ASYNC);
    if (err == ESP_OK) err = cc1101_strobe(CC1101_STX);
    if (err != ESP_OK) {
        return err;
    }
    /* The chip now modulates whatever GDO0 sees: the lead-in while it comes
     * up, then the frame. The last bit's level stays until enter_rx()'s SIDLE
     * ends the carrier. */
    pin_to(s_rmt_sig);
    rmt_transmit_config_t tc = { .loop_count = 0, .flags.eot_level = (uint32_t)last };
    int64_t start = esp_timer_get_time();
    esp_err_t r = rmt_transmit(s_rmt, s_copy, s_syms, ns * sizeof(s_syms[0]), &tc);
    if (r == ESP_OK) {
        r = rmt_tx_wait_all_done(s_rmt, (int)(expect / 1000) + ASYNC_DONE_SLACK_MS);
    }
    int64_t on_air = esp_timer_get_time() - start;
    if (r == ESP_ERR_TIMEOUT) {
        *broken = "the RMT didn't finish";
        rmt_disable(s_rmt);
        rmt_enable(s_rmt);
    } else if (r != ESP_OK) {
        *broken = esp_err_to_name(r);
    } else if (on_air < expect - TX_SHORT_SLACK_US) {
        *broken = "cut short";
    }
    pin_to(s_spi_sig);
    return ESP_OK;
}
#endif /* HAVE_ASYNC */

esp_err_t radio_tx_enable(bool on)
{
    ESP_RETURN_ON_FALSE(s_present, ESP_ERR_INVALID_STATE, TAG, "no radio");
#if HAVE_ASYNC
    if (on && s_cfg.tx_mode == RADIO_TX_ASYNC && !s_async_tried) {
        s_async_tried = true;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        cc1101_strobe(CC1101_SIDLE);
        s_async_ok = async_setup() == ESP_OK;
        enter_rx();
        xSemaphoreGive(s_lock);
        if (!s_async_ok) {
            ESP_LOGW(TAG, "asynchronous transmit is not available: using 5x oversampling");
        }
        taskENTER_CRITICAL(&s_status_lock);
        s_status.async_ok = s_async_ok;
        taskEXIT_CRITICAL(&s_status_lock);
    }
#endif
    if (on) {
        ESP_RETURN_ON_ERROR(radio_set_pa(RADIO_PA_10DBM), TAG, "PA");
    }
    if (on != s_tx_on) {
        ESP_LOGW(TAG, "transmit is %s", on ? "ON" : "off");
    }
    s_tx_on = on;
    return ESP_OK;
}

esp_err_t radio_tx_raw(const uint8_t *frame, size_t len, bool plain)
{
    if (!s_tx_on) {
        return ESP_ERR_NOT_ALLOWED;
    }
    ESP_RETURN_ON_FALSE(len >= RADIO_FRAME_MIN && len <= RADIO_FRAME_MAX, ESP_ERR_INVALID_SIZE,
                        TAG, "frame %u B", (unsigned)len);

    /* The preamble is generated here, not by the chip: its own is 0xAA, which
     * spliced onto 0x55..F0 breaks the alternating run. */
    uint8_t buf[PREAMBLE + 1 + RADIO_FRAME_MAX];
    size_t n = PREAMBLE;
    memset(buf, 0x55, PREAMBLE);
    buf[n++] = SOF;
    memcpy(&buf[n], frame, len);
    n += len;
    for (size_t i = 0; i < n; i++) {
        buf[i] ^= AIR_XOR;
    }

    const char *broken = NULL;
    esp_err_t err;
    xSemaphoreTake(s_lock, portMAX_DELAY);
#if HAVE_ASYNC
    if (s_async_ok && !plain) {
        err = tx_async(buf, n, &broken);
    } else
#endif
    {
        err = tx_fifo(buf, n, !plain, &broken);
    }
    esp_err_t rx_err = enter_rx();      /* SIDLE first: the carrier ends */
    xSemaphoreGive(s_lock);

    if (err != ESP_OK || broken) {
        ESP_LOGE(TAG, "transmit: %s", broken ? broken : esp_err_to_name(err));
    }
    count_tx(err != ESP_OK || broken);
    return err != ESP_OK ? err : rx_err;
}

#else /* !CONFIG_DEVILINK_TX_ALLOWED: a sniffer-only image */

esp_err_t radio_set_pa(uint8_t pa)
{
    (void)pa;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t radio_tx_enable(bool on)
{
    return on ? ESP_ERR_NOT_SUPPORTED : ESP_OK;
}

esp_err_t radio_tx_raw(const uint8_t *frame, size_t len, bool plain)
{
    (void)frame;
    (void)len;
    (void)plain;
    return ESP_ERR_NOT_SUPPORTED;
}

#endif
