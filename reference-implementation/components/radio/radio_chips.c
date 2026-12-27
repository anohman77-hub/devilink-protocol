/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
#include "radio_chips.h"

#include <stdbool.h>

void radio_chips5(const uint8_t *in, size_t n, uint8_t *out)
{
    for (size_t i = 0; i < n; i++) {
        /* the byte's 40 chips, the first in bit 39 */
        uint64_t v = 0;
        for (int b = 7; b >= 0; b--) {
            v = v << 5 | ((in[i] >> b) & 1 ? 0x1Fu : 0u);
        }
        for (int k = 0; k < 5; k++) {
            out[5 * i + k] = (uint8_t)(v >> (32 - 8 * k));
        }
    }
}

/* ---- asynchronous transmit's symbols ---- */

typedef struct {
    uint32_t *out;
    size_t    cap;
    size_t    halves;       /* written so far */
    bool      over;         /* more than cap symbols */
} halves_t;

static void put_half(halves_t *h, int level, uint32_t ticks)
{
    size_t s = h->halves / 2;
    if (s >= h->cap) {
        h->over = true;
        return;
    }
    if (h->halves % 2 == 0) {
        h->out[s] = RADIO_SYM(ticks, level, 0, 0);
    } else {
        h->out[s] |= RADIO_SYM(0, 0, ticks, level);
    }
    h->halves++;
}

/* A run of one level as `pieces` halves of near-equal length. */
static void put_run(halves_t *h, int level, uint32_t ticks, uint32_t pieces)
{
    for (uint32_t k = 0; k < pieces; k++) {
        put_half(h, level, ticks / pieces + (k < ticks % pieces ? 1 : 0));
    }
}

/* The fewest halves a run fits in. */
static uint32_t pieces_for(uint32_t ticks)
{
    return (ticks + RADIO_SYM_DUR_MAX - 1) / RADIO_SYM_DUR_MAX;
}

size_t radio_async_symbols(const uint8_t *bytes, size_t n, uint32_t lead_ticks,
                           uint32_t bit_ticks, uint32_t *out, size_t cap, int *last_level)
{
    halves_t h = { .out = out, .cap = cap };
    int level = 0;
    uint32_t run = lead_ticks;
    for (size_t i = 0; i < n; i++) {
        for (int b = 7; b >= 0; b--) {
            int v = (bytes[i] >> b) & 1;
            if (v != level && run) {
                put_run(&h, level, run, pieces_for(run));
                run = 0;
            }
            level = v;
            run += bit_ticks;
        }
    }
    if (run) {
        /* The halves must come out even: the last symbol's second half can't
         * be 0 ticks, which the RMT takes for the end. So the last run takes
         * one piece more if need be; a run is at least one bit (or the
         * lead-in), so each piece stays at least half of one. */
        uint32_t p = pieces_for(run);
        if ((h.halves + p) % 2) {
            p++;
        }
        put_run(&h, level, run, p);
    }
    if (last_level) {
        *last_level = level;
    }
    return h.over ? 0 : h.halves / 2;
}
