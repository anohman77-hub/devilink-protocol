/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * A minimal CC: takes over an existing network as node 1.
 *
 * One task on top of the link layer (zwave.h). It answers the RSs when they
 * call, polls every FT once per 4 minutes with the room's demand, tells an FT
 * at once when its room's setpoint changes, and repeats the original CC's boot
 * walk and 4-hourly sweep (devilink-protocol-specification.md, section 5).
 *
 * Left out, compared with the original: adding devices, schedules, the away,
 * comfort and frost holds, and locking an RS's buttons.
 *
 * Safety: transmit stays off for the first 30 s, and is turned off for good
 * if another CC is heard, then or later. Two node 1s must never be on the air
 * together.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "ctl_rules.h"
#include "esp_err.h"
#include "radio.h"
#include "zwave.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t     key[DL_KEY_LEN];
    ctl_gains_t gains;
    /* A room's configuration changed (a button at its RS, or the integral
     * worth keeping): save it. From the controller's task. */
    void      (*on_change)(int room, const ctl_room_t *cfg);
} ctl_config_t;

typedef enum {
    CTL_LISTENING,          /* the first 30 s: nothing is sent */
    CTL_BOOT_WALK,          /* every FT to demand 0, then its real value */
    CTL_RUNNING,
    CTL_STOPPED,            /* another CC was heard: transmit is off until a restart */
} ctl_phase_t;

typedef struct {
    ctl_phase_t phase;
    uint32_t    cycles;         /* 4-minute rounds started */
    uint32_t    polls;          /* FT requests that expect an answer */
    uint32_t    polls_missed;   /* of them: undelivered or no answer */
    uint32_t    answers;        /* RS calls answered */
    uint32_t    unanswered;     /* and not: not one of our rooms, or an unknown register */
    uint32_t    other_cc;       /* frames heard from another CC */
} ctl_info_t;

/* After zw_start(), with the radio's transmit still off: the controller turns
 * it on itself. `rooms` is copied. */
esp_err_t ctl_start(const ctl_config_t *cfg, const ctl_room_t *rooms, int n);

/* For zw_config_t: a frame for node 1, and every frame heard. */
void ctl_on_rx(const zw_rx_t *rx);
void ctl_on_frame(const radio_frame_t *f);

/* A copy of a room and its state; either may be NULL. False past the last. */
bool ctl_get_room(int i, ctl_room_t *cfg, ctl_state_t *st);

/* New settings for a room. Its nodes can't be changed here. The FT is told at
 * once. on_change is not called. */
esp_err_t ctl_set_room(int i, const ctl_room_t *cfg);

void ctl_get_info(ctl_info_t *out);
const char *ctl_phase_name(ctl_phase_t p);

#ifdef __cplusplus
}
#endif
