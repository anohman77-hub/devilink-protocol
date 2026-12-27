/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
#include "cc1101.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "cc1101";

#define HDR_READ        0x80
#define HDR_BURST       0x40
#define REG_PATABLE     0x3E
#define REG_FIFO        0x3F

/* After SRES the crystal has to restart, which the datasheet puts at ~150 us
 * typical; 5 ms covers slow modules without hiding a missing chip for long. */
#define CHIP_RDY_TIMEOUT_US 5000

static spi_device_handle_t s_dev;
static cc1101_config_t     s_cfg;

/*
 * CHIP_RDYn: SO goes low once the crystal runs. Only observable with SO on a
 * pin of its own; in 3-wire mode the shared data line is ours to drive between
 * transactions, so there the wait is a fixed delay after SRES instead (the
 * only time the crystal is off -- the radio is never put to sleep).
 */
static esp_err_t wait_chip_ready(void)
{
    if (s_cfg.three_wire) {
        return ESP_OK;
    }
    int64_t deadline = esp_timer_get_time() + CHIP_RDY_TIMEOUT_US;
    while (gpio_get_level(s_cfg.pin_miso)) {
        if (esp_timer_get_time() > deadline) {
            return ESP_ERR_TIMEOUT;
        }
    }
    return ESP_OK;
}

/*
 * One CSn-framed access. The header goes out in the SPI command phase, then
 * either `tx` is written or `rx` is read -- never both, which half-duplex
 * forbids and the CC1101 never needs: the status bytes it clocks out while
 * receiving are ignored. Data is at most one FIFO, 64 bytes, the non-DMA limit.
 */
static esp_err_t access(uint8_t header, const uint8_t *tx, uint8_t *rx, size_t len)
{
    ESP_RETURN_ON_FALSE(s_dev, ESP_ERR_INVALID_STATE, TAG, "cc1101_init() first");
    ESP_RETURN_ON_FALSE(len <= CC1101_FIFO_SIZE, ESP_ERR_INVALID_SIZE, TAG, "%u B", (unsigned)len);

    spi_transaction_t t = {
        .cmd       = header,
        .length    = tx ? len * 8 : 0,
        .rxlength  = rx ? len * 8 : 0,
        .tx_buffer = tx,
        .rx_buffer = rx,
    };

    esp_err_t err = spi_device_acquire_bus(s_dev, portMAX_DELAY);
    if (err != ESP_OK) {
        return err;
    }
    gpio_set_level(s_cfg.pin_cs, 0);
    err = wait_chip_ready();
    if (err == ESP_OK) {
        err = spi_device_polling_transmit(s_dev, &t);
    }
    gpio_set_level(s_cfg.pin_cs, 1);
    spi_device_release_bus(s_dev);
    return err;
}

esp_err_t cc1101_write_burst(uint8_t reg, const uint8_t *data, size_t len)
{
    return access(reg | (len > 1 ? HDR_BURST : 0), data, NULL, len);
}

esp_err_t cc1101_read_burst(uint8_t reg, uint8_t *data, size_t len)
{
    return access(reg | HDR_READ | (len > 1 ? HDR_BURST : 0), NULL, data, len);
}

esp_err_t cc1101_write_reg(uint8_t reg, uint8_t value)
{
    return cc1101_write_burst(reg, &value, 1);
}

esp_err_t cc1101_read_reg(uint8_t reg, uint8_t *value)
{
    return cc1101_read_burst(reg, value, 1);
}

esp_err_t cc1101_strobe(uint8_t cmd)
{
    return access(cmd, NULL, NULL, 0);
}

esp_err_t cc1101_read_status(uint8_t reg, uint8_t *value)
{
    /* 0x30..0x3D with the burst bit are status registers, not strobes. */
    return access(reg | HDR_READ | HDR_BURST, NULL, value, 1);
}

esp_err_t cc1101_fifo_bytes(uint8_t reg, uint8_t *value)
{
    uint8_t a, b;
    ESP_RETURN_ON_ERROR(cc1101_read_status(reg, &a), TAG, "fifo bytes");
    for (int i = 0; i < 8; i++) {
        ESP_RETURN_ON_ERROR(cc1101_read_status(reg, &b), TAG, "fifo bytes");
        if (a == b) {
            *value = a;
            return ESP_OK;
        }
        a = b;
    }
    return ESP_ERR_INVALID_RESPONSE;
}

esp_err_t cc1101_write_patable(const uint8_t *pa, size_t len)
{
    /* Always burst: a single-byte write would only set PATABLE[0]. */
    ESP_RETURN_ON_FALSE(len >= 1 && len <= 8, ESP_ERR_INVALID_SIZE, TAG, "patable %u", (unsigned)len);
    return access(REG_PATABLE | HDR_BURST, pa, NULL, len);
}

esp_err_t cc1101_write_fifo(const uint8_t *data, size_t len)
{
    ESP_RETURN_ON_FALSE(len >= 1, ESP_ERR_INVALID_SIZE, TAG, "empty fifo write");
    return access(REG_FIFO | HDR_BURST, data, NULL, len);
}

esp_err_t cc1101_read_fifo(uint8_t *data, size_t len)
{
    ESP_RETURN_ON_FALSE(len >= 1, ESP_ERR_INVALID_SIZE, TAG, "empty fifo read");
    return access(REG_FIFO | HDR_READ | HDR_BURST, NULL, data, len);
}

int cc1101_rssi_dbm(uint8_t raw)
{
    int v = raw >= 128 ? (int)raw - 256 : raw;
    return v / 2 - 74;
}

esp_err_t cc1101_init(const cc1101_config_t *cfg, uint8_t *partnum, uint8_t *version)
{
    s_cfg = *cfg;

    gpio_config_t cs = {
        .pin_bit_mask = 1ULL << cfg->pin_cs,
        .mode         = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&cs), TAG, "CS gpio");
    gpio_set_level(cfg->pin_cs, 1);

    spi_device_interface_config_t dev = {
        .command_bits   = 8,
        .mode           = 0,
        .clock_speed_hz = cfg->clock_hz,
        .spics_io_num   = -1,
        .queue_size     = 1,
        .flags          = SPI_DEVICE_HALFDUPLEX | (cfg->three_wire ? SPI_DEVICE_3WIRE : 0),
    };
    ESP_RETURN_ON_ERROR(spi_bus_add_device(cfg->host, &dev, &s_dev), TAG, "add device");

    /*
     * Manual power-on reset (datasheet 19.1.2): strobe CSn low/high, hold high
     * >40 us, then SRES. In 4-wire mode access() waits for SO low before the
     * strobe and, via the next access, after it; in 3-wire mode the wait after
     * is a fixed delay well past the crystal's start-up time.
     */
    gpio_set_level(cfg->pin_cs, 0);
    esp_rom_delay_us(10);
    gpio_set_level(cfg->pin_cs, 1);
    esp_rom_delay_us(50);

    esp_err_t err = cc1101_strobe(CC1101_SRES);
    if (err == ESP_ERR_TIMEOUT) {
        ESP_LOGW(TAG, "SO never went low on CS GPIO%d: no CC1101 wired", cfg->pin_cs);
        return ESP_ERR_NOT_FOUND;
    }
    ESP_RETURN_ON_ERROR(err, TAG, "SRES");
    if (cfg->three_wire) {
        esp_rom_delay_us(2000);
    }

    /*
     * With nothing wired, a 3-wire read returns whatever the floating data line
     * holds; the caller's pull-up makes that 0xFF, which the VERSION check
     * below rejects. That check is the only presence test in 3-wire mode.
     */
    uint8_t pn = 0xFF, ver = 0xFF;
    ESP_RETURN_ON_ERROR(cc1101_read_status(CC1101_PARTNUM, &pn), TAG, "PARTNUM");
    ESP_RETURN_ON_ERROR(cc1101_read_status(CC1101_VERSION, &ver), TAG, "VERSION");
    if (partnum) {
        *partnum = pn;
    }
    if (version) {
        *version = ver;
    }
    if (ver == 0x00 || ver == 0xFF) {
        ESP_LOGW(TAG, "no CC1101 on CS GPIO%d: PARTNUM 0x%02x VERSION 0x%02x", cfg->pin_cs, pn, ver);
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "found: PARTNUM 0x%02x VERSION 0x%02x (%s SPI)", pn, ver,
             cfg->three_wire ? "3-wire" : "4-wire");
    return ESP_OK;
}
