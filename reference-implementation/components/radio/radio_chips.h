/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * The two transmit encodings of cc1101-zwave-phy.md, section 4. Plain C, no
 * ESP-IDF calls: tested on a PC by test/host_test.c.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * 5x oversampling: each bit becomes five equal chips, so at 199,951.2 Bd the
 * air carries 39,990.2 bps NRZ. `n` bytes in, 5 x n out: bit 7 of in[0]
 * becomes the first five chips, MSB first, as the CC1101 sends a FIFO byte.
 */
void radio_chips5(const uint8_t *in, size_t n, uint8_t *out);

/*
 * Asynchronous transmit: the bits as RMT symbols, the levels the RMT puts on
 * GDO0 for the CC1101 to modulate. A symbol is two (level, duration) halves in
 * rmt_symbol_word_t's layout, built here without the IDF: duration0 in bits
 * 0..14, level0 bit 15, duration1 bits 16..30, level1 bit 31 (radio.c checks
 * it against the driver's type).
 */
#define RADIO_SYM(d0, l0, d1, l1) \
    ((uint32_t)(d0) | (uint32_t)(l0) << 15 | (uint32_t)(d1) << 16 | (uint32_t)(l1) << 31)
#define RADIO_SYM_DUR_MAX       32767   /* ticks a half holds */
/* Room for the longest frame with every bit alternating, and the RMT's end
 * marker. */
#define RADIO_ASYNC_SYMBOLS_MAX 512

/*
 * `n` bytes, MSB first as the FIFO sends them, after a lead-in of `lead_ticks`
 * at level 0 (0: none), each bit `bit_ticks` long. A run of equal bits is one
 * half, split where it exceeds RADIO_SYM_DUR_MAX; no half is 0 ticks long
 * (that would end the transmission there), so an odd last half is split in
 * two. Returns the number of symbols written to `out`, or 0 if more than `cap`
 * would be needed. `last_level`, if given, gets the last bit's level.
 */
size_t radio_async_symbols(const uint8_t *bytes, size_t n, uint32_t lead_ticks,
                           uint32_t bit_ticks, uint32_t *out, size_t cap, int *last_level);
