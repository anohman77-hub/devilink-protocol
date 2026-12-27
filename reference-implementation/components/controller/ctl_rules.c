/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
#include "ctl_rules.h"

#include <string.h>

void ctl_room_defaults(ctl_room_t *room, const char *name, uint8_t ft, uint8_t rs)
{
    *room = (ctl_room_t){
        .ft = ft, .rs = rs, .on = true,
        .setpoint = CTL_SETPOINT_DEF, .min = DL_TEMP_MIN, .max = DL_TEMP_MAX,
    };
    strncpy(room->name, name, sizeof(room->name) - 1);
}

/* ---- demand, specification section 6 ------------------------------------ */

#define DT_MAX_S    600.0f      /* a long gap is not integrated in one step */

/*
 * One PI channel. P alone fits the original CC's step responses, about 130
 * per degree; the slow integral is for the steady demand a room needs just to
 * hold its setpoint. No integration further into a saturated output, at
 * either end.
 */
static float channel(int16_t want, int16_t have, const ctl_gains_t *g, float dt_s, float *integ)
{
    float p = g->kp * (want - have) / 100.0f;
    if (g->ti_s > 0) {
        float di = p * dt_s / g->ti_s;
        float out = p + *integ;
        if (!(out >= 255 && di > 0) && !(out <= 0 && di < 0)) {
            *integ += di;
        }
        *integ = *integ < 0 ? 0 : *integ > 255 ? 255 : *integ;
    }
    return p + *integ;
}

uint8_t ctl_demand(const ctl_room_t *room, ctl_state_t *st, const ctl_gains_t *g,
                   int64_t now_us)
{
    float dt = st->eval_us ? (now_us - st->eval_us) / 1e6f : 0;
    dt = dt < 0 ? 0 : dt > DT_MAX_S ? DT_MAX_S : dt;
    st->eval_us = now_us;

    float air = 0, floor = 0;
    if (!room->on) {
        /* heat off drops the floor minimum too, as the original CC does */
        st->air_i = 0;
        st->floor_i = 0;
    } else {
        if (room->rs) {
            bool fresh = st->air_us && now_us - st->air_us < CTL_AIR_MAX_S * 1000000LL;
            air = fresh ? channel(room->setpoint, st->air, g, dt, &st->air_i) : st->air_i;
        }
        if (room->floor_min && st->floor_us) {
            floor = channel(room->floor_min, st->floor, g, dt, &st->floor_i);
        }
    }
    float d = air > floor ? air : floor;
    st->demand = d <= 0 ? 0 : d >= 255 ? 255 : (uint8_t)(d + 0.5f);
    return st->demand;
}

/* ---- served to the RS, specification sections 5.2 and 7.1 --------------- */

bool ctl_serve(uint16_t id, const ctl_room_t *room, const ctl_state_t *st, uint16_t *value)
{
    switch (id) {
    case 0x7001:
        *value = 1;             /* always */
        return true;
    case DL_REG_ROOM_OFF:
        *value = room->on ? 0 : DL_ROOM_OFF;
        return true;
    case DL_REG_RS_LOCK:        /* no locks or holds here: the buttons work */
    case 0x7100:                /* always 0 */
    case 0x0326:
    case 0x0327:
        *value = 0;
        return true;
    case 0x0323:
        *value = 40;            /* always */
        return true;
    case DL_REG_FLOOR_TEMP:     /* the room's floor, not its air */
        *value = st->floor_us ? (uint16_t)st->floor : 0;
        return true;
    /* The second bank, 0x0305-0x0307, has never differed from the first. A
     * room with its heat off is served 7.00 C; its setpoint is kept. */
    case DL_REG_SETPOINT:
    case 0x0305:
        *value = (uint16_t)(room->on ? room->setpoint : DL_TEMP_MIN);
        return true;
    case DL_REG_MIN_LIMIT:
    case 0x0306:
        *value = (uint16_t)room->min;
        return true;
    case DL_REG_MAX_LIMIT:
    case 0x0307:
        *value = (uint16_t)room->max;
        return true;
    case 0x0325:
        *value = CTL_STEP;
        return true;
    /* Some RS units read these at times, and no answer of the original CC's
     * has been seen. A guess: what the CC writes to them at boot, else 0. */
    case 0x0320:
        *value = 0x0708;
        return true;
    case 0x0321:
        *value = 0x012C;
        return true;
    case 0x0322:
    case 0x0324:
        *value = 0;
        return true;
    default:
        return false;
    }
}

/* ---- written by the RS -------------------------------------------------- */

bool ctl_is_sentinel(const dl_pdu_t *req)
{
    for (int i = 0; i < req->nwrite; i++) {
        const dl_reg_t *w = &req->writes[i];
        if ((w->id == DL_REG_ROOM_TEMP && !dl_temp_ok((int16_t)w->value)) ||
            (w->id == DL_REG_BATTERY && w->value == 0)) {
            return true;
        }
    }
    return false;
}

int16_t ctl_clamp_setpoint(const ctl_room_t *room, int value)
{
    int v = (value + CTL_STEP / 2) / CTL_STEP * CTL_STEP;
    return (int16_t)(v < room->min ? room->min : v > room->max ? room->max : v);
}

ctl_write_t ctl_accept_write(ctl_room_t *room, ctl_state_t *st, const dl_reg_t *w,
                             bool sentinel, int64_t now_us)
{
    switch (w->id) {
    case DL_REG_ROOM_TEMP:
        if (!dl_temp_ok((int16_t)w->value)) {
            return CTL_W_DISCARDED;
        }
        st->air = (int16_t)w->value;
        st->air_us = now_us;
        return CTL_W_TAKEN;

    case DL_REG_BATTERY:
        if (w->value == 0 || w->value > 100) {
            return CTL_W_DISCARDED;
        }
        st->battery = (uint8_t)w->value;
        return CTL_W_TAKEN;

    case DL_REG_SETPOINT: {
        /* The RS stops at the limits itself, and its buttons do nothing
         * while the heat is off; checked here for one that disagrees. */
        if (sentinel || !room->on || !dl_temp_ok((int16_t)w->value)) {
            return CTL_W_DISCARDED;
        }
        int16_t v = ctl_clamp_setpoint(room, (int16_t)w->value);
        if (v == room->setpoint) {
            return CTL_W_TAKEN;
        }
        room->setpoint = v;
        return CTL_W_CHANGED;
    }

    default:
        return CTL_W_UNKNOWN;
    }
}

/* ---- requests ----------------------------------------------------------- */

/* The FT's settings: the same for every FT, demand apart (specification
 * sections 5.1 and 7.2). Most of their meanings are not known. */
static uint16_t block_value(uint16_t id, uint8_t demand)
{
    switch (id) {
    case 0x7014:        return 0x14;
    case 0x7015:        return 0x7FE5;
    case 0x7017:        return 10080;       /* the minutes in a week */
    case 0x701B:        return 0x18;
    case DL_REG_DEMAND: return demand;
    case 0x7020:        return 3500;
    case DL_REG_PUSH:
    case 0x7105:        return 1;
    case 0x0320:        return 0x0708;      /* the RS's boot write */
    case 0x0321:        return 0x012C;
    default:            return 0;           /* 7016, 7018, 7019 */
    }
}

/* Registers in the order the original CC sends them. */
static const struct {
    const char *name;
    uint16_t    writes[10];
    uint16_t    reads[3];
} s_req[CTL_REQ_KINDS] = {
    [CTL_FT_POLL] = { "poll",
        { 0x7014, 0x7015, 0x7016, 0x7017, 0x7018, 0x701B, 0x701F, 0x7020, 0x7105 },
        { 0x0304 } },
    [CTL_FT_STATUS] = { "status", { 0 }, { 0x03F0, 0x7019 } },
    [CTL_FT_PUSH] = { "push",
        { 0x7014, 0x7015, 0x7016, 0x7017, 0x7018, 0x701B, 0x701F, 0x7020, 0x7021, 0x7105 },
        { 0 } },
    [CTL_FT_BOOT_STATUS] = { "boot status", { 0 }, { 0x0304, 0x03F0, 0x7019 } },
    [CTL_FT_SWEEP] = { "sweep",
        { 0x7014, 0x7015, 0x7016, 0x7017, 0x7018, 0x7019, 0x701B, 0x701F, 0x7020 },
        { 0 } },
    [CTL_FT_SWEEP_STATUS] = { "sweep status", { 0x7105 }, { 0x0304, 0x03F0, 0x7019 } },
    [CTL_RS_INIT] = { "RS boot write", { 0x0320, 0x0321 }, { 0 } },
};

const char *ctl_req_name(ctl_req_t kind)
{
    return kind < CTL_REQ_KINDS ? s_req[kind].name : "?";
}

size_t ctl_build_request(uint8_t *out, size_t cap, const uint8_t key[DL_KEY_LEN],
                         ctl_req_t kind, uint8_t seq, uint8_t demand)
{
    if (kind >= CTL_REQ_KINDS) {
        return 0;
    }
    dl_reg_t w[10];
    int nw = 0, nr = 0;
    for (; nw < 10 && s_req[kind].writes[nw]; nw++) {
        w[nw].id = s_req[kind].writes[nw];
        w[nw].value = block_value(w[nw].id, demand);
    }
    while (nr < 3 && s_req[kind].reads[nr]) {
        nr++;
    }
    return dl_build_request(out, cap, key, seq, 0x00, w, nw, s_req[kind].reads, nr);
}
