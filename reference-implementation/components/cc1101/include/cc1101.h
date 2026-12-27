/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * TI CC1101 sub-GHz transceiver: SPI register access, strobes and FIFOs.
 *
 * Deliberately PHY-agnostic: what the radio is configured *for* (DEVIlink's
 * 868.42 MHz / 40 kbps / no hardware CRC) lives in the radio component. This
 * layer only knows the chip.
 *
 * Chip select is driven by hand rather than by the SPI peripheral. The CC1101
 * signals readiness by pulling SO (MISO) low after CSn falls, and nothing may
 * be clocked before that; the SPI driver's automatic CS cannot wait for it.
 * The bus is acquired for each access, so another device can share it.
 *
 * Two wirings:
 *   4-wire  SI, SO, SCLK, CSn as usual.
 *   3-wire  SI and SO share one data line, SO through a ~1 kohm resistor:
 *           the CC1101 clocks status bytes out of SO while it receives, and
 *           the resistor lets the ESP32's push-pull output win that overlap.
 *           Costs the CHIP_RDYn wait (see cc1101.c).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Configuration registers used outside this driver. */
#define CC1101_IOCFG2       0x00
#define CC1101_IOCFG0       0x02
#define CC1101_PKTLEN       0x06
#define CC1101_PKTCTRL0     0x08
#define CC1101_MDMCFG4      0x10
#define CC1101_MDMCFG3      0x11
#define CC1101_MDMCFG2      0x12
#define CC1101_FSCTRL0      0x0C    /* FREQOFF: FREQEST's units, added to the carrier */
#define CC1101_FOCCFG       0x19
#define CC1101_BSCFG        0x1A
#define CC1101_AGCCTRL2     0x1B
#define CC1101_AGCCTRL1     0x1C
#define CC1101_AGCCTRL0     0x1D

/* Command strobes. */
#define CC1101_SRES         0x30
#define CC1101_SCAL         0x33
#define CC1101_SRX          0x34
#define CC1101_STX          0x35
#define CC1101_SIDLE        0x36
#define CC1101_SFRX         0x3A
#define CC1101_SFTX         0x3B
#define CC1101_SNOP         0x3D

/* Status registers (read with the burst bit set, which the driver adds). */
#define CC1101_PARTNUM      0x30
#define CC1101_VERSION      0x31
#define CC1101_FREQEST      0x32    /* offset estimate, f_xosc / 2^14 per LSB */
#define CC1101_LQI          0x33
#define CC1101_RSSI         0x34
#define CC1101_MARCSTATE    0x35
#define CC1101_TXBYTES      0x3A
#define CC1101_RXBYTES      0x3B

/* MARCSTATE values the radio component cares about. */
#define CC1101_STATE_IDLE           0x01
#define CC1101_STATE_RX             0x0D
#define CC1101_STATE_RXFIFO_OVERFLOW 0x11
#define CC1101_STATE_TX             0x13
#define CC1101_STATE_TXFIFO_UNDERFLOW 0x16

#define CC1101_FIFO_SIZE    64

typedef struct {
    spi_host_device_t host;     /* bus already initialised by the caller */
    gpio_num_t        pin_cs;
    gpio_num_t        pin_miso; /* 4-wire: read directly for the CHIP_RDYn wait */
    bool              three_wire;
    int               clock_hz;
} cc1101_config_t;

/*
 * Adds the device to the bus, resets the chip and reads PARTNUM/VERSION.
 * ESP_ERR_NOT_FOUND if SO never goes low (4-wire) or the ID is implausible,
 * which is how a missing chip shows in 3-wire mode. A genuine CC1101 reads
 * PARTNUM 0x00, VERSION 0x14 (0x04 on older silicon and many clones).
 */
esp_err_t cc1101_init(const cc1101_config_t *cfg, uint8_t *partnum, uint8_t *version);

esp_err_t cc1101_write_reg(uint8_t reg, uint8_t value);
esp_err_t cc1101_read_reg(uint8_t reg, uint8_t *value);
esp_err_t cc1101_write_burst(uint8_t reg, const uint8_t *data, size_t len);
esp_err_t cc1101_read_burst(uint8_t reg, uint8_t *data, size_t len);
esp_err_t cc1101_strobe(uint8_t cmd);

/* Status register read; `reg` is one of CC1101_PARTNUM..CC1101_RXBYTES. */
esp_err_t cc1101_read_status(uint8_t reg, uint8_t *value);

/*
 * RXBYTES/TXBYTES read until two consecutive reads agree (CC1101 errata:
 * a read racing a FIFO update can return garbage). Bit 7 is the
 * overflow/underflow flag, bits 6:0 the byte count.
 */
esp_err_t cc1101_fifo_bytes(uint8_t reg, uint8_t *value);

esp_err_t cc1101_write_patable(const uint8_t *pa, size_t len);
esp_err_t cc1101_write_fifo(const uint8_t *data, size_t len);
esp_err_t cc1101_read_fifo(uint8_t *data, size_t len);

/* RSSI register value converted to dBm (datasheet offset 74 dB). */
int cc1101_rssi_dbm(uint8_t raw);

#ifdef __cplusplus
}
#endif
