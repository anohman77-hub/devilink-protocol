/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * DEVIlink radio: the CC1101 configured for the Z-Wave R2 PHY (868.42 MHz,
 * 40 kbps NRZ 2-FSK, +-20 kHz) with the hardware CRC off, so that the
 * link-layer checksum (standard Z-Wave, XOR seeded 0xFF) is done in software.
 *
 * A PHY driver with no task of its own. One task owns it: the sniffer's while
 * sniffing, the link layer's (components/zwave) while acting as the
 * controller. radio_get_status() and radio_tx_enable() are for any task. The
 * MAC rules (ACK, CCA, retries) live in the link layer, not here.
 *
 * The register values and the reasons for them are in cc1101-zwave-phy.md.
 *
 * A received "frame" here is the Z-Wave MAC frame: everything after the 0xF0
 * start-of-frame, i.e. home id (4), src (1), frame control (2), length (1),
 * dst (1), payload, checksum (1). The length byte counts all of it.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RADIO_FRAME_MAX     64
#define RADIO_FRAME_MIN     10
#define RADIO_CKS_SEED      0xFF

typedef struct {
    uint8_t  data[RADIO_FRAME_MAX];
    uint8_t  len;
    int8_t   rssi_dbm;
    int8_t   freqest;       /* the sender's carrier offset, ~1587 Hz per LSB */
    bool     cks_ok;
    bool     repaired;      /* cks_ok only after the link layer put one bit back */
    int64_t  end_us;        /* esp_timer time of the frame's last bit, to about
                               0.2 ms: the ACK turnaround counts from it */
} radio_frame_t;

/* How data frames are sent (cc1101-zwave-phy.md, section 4). ACKs always go
 * at the plain rate: one fits the FIFO whole and is too short to drift. */
typedef enum {
    RADIO_TX_5X = 0,        /* 5x oversampled through the FIFO, -244 ppm */
    RADIO_TX_ASYNC,         /* the RMT clocks the bits into GDO0, ~0 ppm */
} radio_tx_mode_t;

typedef struct {
    int   spi_host;         /* spi_host_device_t */
    int   pin_sclk;
    int   pin_mosi;         /* SI; in 3-wire mode also SO, through ~1 kohm */
    int   pin_miso;         /* SO; -1 in 3-wire mode */
    int   pin_cs;
    bool  three_wire;
    int   spi_hz;
    radio_tx_mode_t tx_mode;
    int   pin_gdo0;         /* RADIO_TX_ASYNC: the GPIO wired to GDO0, or -1 when
                               GDO0 is tied to pin_mosi through 10 kohm */
} radio_config_t;

typedef struct {
    bool     present;       /* CC1101 answered at init */
    uint8_t  partnum;
    uint8_t  version;
    bool     tx_enabled;    /* radio_tx_enable() */
    bool     async_ok;      /* asynchronous transmit is in use */
    uint32_t frames_ok;     /* checksum good */
    uint32_t frames_bad;    /* plausible length, checksum bad */
    uint32_t noise_syncs;   /* sync matched but the length byte is impossible */
    int8_t   rssi_peak_dbm; /* strongest RSSI over the last 10 s, frame or not: a
                               peak without frames means the front end hears
                               something but the sync word never matches */
    uint32_t tx_frames;
    uint32_t tx_errors;     /* of them: cut short, underflow or a timeout */
} radio_status_t;

/*
 * Brings up the SPI bus, finds the chip, loads the DEVIlink PHY and starts
 * receiving. ESP_ERR_NOT_FOUND when no CC1101 answers. Transmit is off until
 * radio_tx_enable().
 */
esp_err_t radio_init(const radio_config_t *cfg);

/*
 * Receive, polled. Returns true and fills `f` when a frame has been read in
 * full (checksum verdict in f->cks_ok); the receiver is then already listening
 * again. Also calibrates the synthesizer now and then while idle. Call it at
 * least every millisecond, and as fast as possible while radio_rx_busy().
 */
bool radio_rx_poll(radio_frame_t *f);

/* True while a frame is part-way in: poll without sleeping until it is done. */
bool radio_rx_busy(void);

/*
 * The one gate every transmission passes. Off after radio_init(), and while
 * it is off radio_tx_raw() refuses: nothing can go on air. Only the
 * controller mode turns it on. Two node 1s must never transmit in the same
 * network (zpi7-replacement-cc.md, section 3), so read that first.
 * ESP_ERR_NOT_SUPPORTED in an image built with CONFIG_DEVILINK_TX_ALLOWED off:
 * that one contains no transmit code at all.
 */
esp_err_t radio_tx_enable(bool on);
bool      radio_tx_enabled(void);

/*
 * Transmits one MAC frame (which must already end in its checksum), at once
 * and without listening first: the caller does the CCA. Returns when the
 * frame has been on air and the receiver is listening again; a frame that was
 * part-way in is dropped. `plain`: at the chip's plain 40 kbps setting rather
 * than the configured mode, for ACKs.
 */
esp_err_t radio_tx_raw(const uint8_t *frame, size_t len, bool plain);

/* The current RSSI, for clear channel assessment. */
int radio_rssi_dbm(void);

/* PATABLE[0] for the transmissions that follow. +10 dBm is the chip's
 * maximum; the low one is for ACKing G.9959's low-power frames. */
#define RADIO_PA_10DBM      0xC0
#define RADIO_PA_LOW        0x1D
esp_err_t radio_set_pa(uint8_t pa);

/* Snapshot; callable from any task. */
void radio_get_status(radio_status_t *out);

#ifdef __cplusplus
}
#endif
