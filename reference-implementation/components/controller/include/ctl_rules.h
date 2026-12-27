/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * The controller's rules, without the timing: what each register read by an
 * RS is answered with, what an RS may write, what is sent to an FT, and how
 * much heat a room gets.
 *
 * Plain C, no ESP-IDF calls: tested on a PC by test/host_test.c.
 *
 * See devilink-protocol-specification.md, sections 5 to 7.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "devilink.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Temperatures are in 1/100 C throughout, as on the air. */

#define CTL_ROOMS_MAX       32
#define CTL_NAME_LEN        16
#define CTL_SETPOINT_DEF    2100    /* where none was heard */
#define CTL_STEP            50      /* the RS's setpoint step, register 0x0325 */

/* A room as configured; kept in flash. */
typedef struct {
    char    name[CTL_NAME_LEN];
    uint8_t ft;             /* its floor thermostat's node, 0 = none */
    uint8_t rs;             /* its room sensor's node, 0 = none: floor minimum only */
    bool    on;             /* false = heat off: demand 0, whatever the temperature */
    bool    fixed_nodes;    /* FT and RS were typed in: the sniffer leaves them alone */
    bool    fixed_settings; /* so were the settings */
    int16_t setpoint;
    int16_t min;            /* the limits an RS keeps its setpoint within */
    int16_t max;
    int16_t floor_min;      /* the floor is kept above this, 0 = no minimum */
    uint8_t base;           /* the control loop's integral, so that a restart
                               doesn't lose what took it a day to find */
} ctl_room_t;

/* What the controller knows about a room while it runs. Zero-initialise. */
typedef struct {
    int16_t air;            /* from the RS; valid when air_us is not 0 */
    int16_t floor;          /* from the FT; valid when floor_us is not 0 */
    int64_t air_us;
    int64_t floor_us;
    uint8_t battery;        /* the RS's, percent, 0 = not heard */
    int64_t rs_us;          /* last heard, 0 = never */
    int64_t ft_us;
    uint8_t demand;         /* as last computed, 0..255 */
    /* the control loop */
    float   air_i;
    float   floor_i;
    int64_t eval_us;
    /* the boot write to the RS */
    bool    rs_init_done;
    uint8_t rs_init_tries;
} ctl_state_t;

typedef struct {
    int kp;                 /* demand steps per degree */
    int ti_s;               /* integral time, 0 = none */
} ctl_gains_t;

/* Sane defaults for a room of `ft` and `rs`. */
void ctl_room_defaults(ctl_room_t *room, const char *name, uint8_t ft, uint8_t rs);

/*
 * The room's demand at `now_us`, 0..255: a PI loop from the air temperature to
 * the setpoint, and a second one from the floor temperature to the floor
 * minimum if there is one; the higher wins. Without an air temperature
 * younger than CTL_AIR_MAX_S the first gives its integral alone, the room's
 * steady need: neither cold nor running away. Updates `st`.
 */
#define CTL_AIR_MAX_S       (3 * 3600)      /* an RS may report only every 40 minutes */
uint8_t ctl_demand(const ctl_room_t *room, ctl_state_t *st, const ctl_gains_t *g,
                   int64_t now_us);

/* The value an RS is served for register `id`. False if no RS is known to
 * read it: then leave the request unanswered. */
bool ctl_serve(uint16_t id, const ctl_room_t *room, const ctl_state_t *st, uint16_t *value);

typedef enum {
    CTL_W_TAKEN,            /* stored, or nothing new */
    CTL_W_CHANGED,          /* a new setpoint: the FT is to be told at once */
    CTL_W_DISCARDED,        /* a sentinel, or not allowed */
    CTL_W_UNKNOWN,          /* not a register an RS is known to write */
} ctl_write_t;

/* True if a request carries the odd values an RS sends while it is being
 * removed or included: nothing else in it may change a setting. */
bool ctl_is_sentinel(const dl_pdu_t *req);

/* One register written by an RS. */
ctl_write_t ctl_accept_write(ctl_room_t *room, ctl_state_t *st, const dl_reg_t *w,
                             bool sentinel, int64_t now_us);

/* To the RS's step, within the room's limits. */
int16_t ctl_clamp_setpoint(const ctl_room_t *room, int value);

/* The requests the CC makes: which registers, in which order, with what. */
typedef enum {
    CTL_FT_POLL,            /* every 4 minutes: the settings and demand, reads the floor */
    CTL_FT_STATUS,          /* right after it */
    CTL_FT_PUSH,            /* demand at once, outside the cycle */
    CTL_FT_BOOT_STATUS,     /* after the push that zeroes an FT at boot */
    CTL_FT_SWEEP,           /* the 4-hourly poll, which also clears 0x7019 */
    CTL_FT_SWEEP_STATUS,
    CTL_RS_INIT,            /* once per boot to each RS */
    CTL_REQ_KINDS
} ctl_req_t;

const char *ctl_req_name(ctl_req_t kind);
size_t ctl_build_request(uint8_t *out, size_t cap, const uint8_t key[DL_KEY_LEN],
                         ctl_req_t kind, uint8_t seq, uint8_t demand);

#ifdef __cplusplus
}
#endif
