/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
#include "sniffer.h"

#include <string.h>

#define SEC(x)          ((int64_t)((x) * 1000000.0))

/* The home ID: this many good frames, this many of them the CC's own business. */
#define HOME_FRAMES     5
#define HOME_DEVILINK   2

/* A frame's repeats: retries, and one copy per leg of a route. */
#define REPEAT_US       SEC(2)

#define KEY_PASSES      2       /* MACs that prove a key */
#define KEY_FAILS       10      /* failures without a pass that rule it out */

/* The MAC doesn't cover the node numbers, so a wrong one gets a vote now and
 * then. A real device's come close together: with a longer gap than GONE_US,
 * the count starts again. */
#define KIND_VOTES      3
/* Corrupt frames name wrong nodes: this many votes outweigh one against. */
#define KIND_RATIO      8

/* The CC serves the floor temperature it last read, and it reads every FT
 * every 4 minutes. Older than this, a later report was missed. */
#define REPORT_FRESH_US SEC(270)
/* Just after a report, the CC may still serve the one before. */
#define REPORT_RACE_US  SEC(5)
#define MATCH_HITS      5
#define MATCH_VALUES    3
/* Silent for this long: the device is gone, or was included again. An RS
 * reports at least every 40 minutes or so, an FT is polled every 4. */
#define GONE_US         SEC(3600)

/* A press at the RS reaches the room's FT 0.7-5 s later. */
#define PRESS_MIN_US    SEC(0.3)
#define PRESS_MAX_US    SEC(6)
#define PRESS_VOTES     2

/* What an RS always reads (specification section 5.2). An answer whose
 * request was missed can be decoded when its width fits only one of these. */
static const uint16_t s_full_block[] = {
    0x7001, 0x7003, 0x03F0, 0x7100, 0x0323, 0x0326, 0x0327, 0x0301,
    0x0302, 0x0303, 0x0304, 0x0305, 0x0306, 0x0307, 0x0325,
};
static const uint16_t s_report_block[] = {
    0x7001, 0x7003, 0x03F0, 0x7100, 0x0323, 0x0326, 0x0327, 0x0304,
};

void sniff_init(sniff_t *s)
{
    memset(s, 0, sizeof(*s));
}

static void inc(uint8_t *v)
{
    if (*v < 255) {
        (*v)++;
    }
}

/* ---- 1. the home ID ----------------------------------------------------- */

static bool to_or_from_cc(const zw_frame_t *f)
{
    static const uint8_t hdr[] = { 0x91, 0x00, 0x02 };
    return (f->src == ZW_OWN_NODE) != (f->dst == ZW_OWN_NODE) &&
           f->payload_len > sizeof(hdr) && memcmp(f->payload, hdr, sizeof(hdr)) == 0;
}

/* Corrupt frames that pass the checksum have an even number of flips in some
 * bit column, one of which may be in the home ID. Under poor reception the
 * same wrong ID does come back, a bit or two from the right one. */
static bool damaged_copy(uint32_t a, uint32_t b)
{
    int bits = 0;
    for (uint32_t x = a ^ b; x; x &= x - 1) {
        bits++;
    }
    return bits <= 2;
}

static void drop_nodes(sniff_t *s)
{
    memset(s->nodes, 0, sizeof(s->nodes));
    memset(s->match, 0, sizeof(s->match));
    memset(&s->pair, 0, sizeof(s->pair));
    memset(&s->press, 0, sizeof(s->press));
    memset(s->pdu, 0, sizeof(s->pdu));
    s->cc_us = 0;
}

static uint32_t count_home(sniff_t *s, const zw_frame_t *f, int64_t t)
{
    sniff_home_t *h = NULL, *victim = &s->homes[0];
    for (int i = 0; i < SNIFF_HOMES; i++) {
        sniff_home_t *e = &s->homes[i];
        if (e->frames && e->home == f->home) {
            h = e;
            break;
        }
        /* a free entry, else the least heard, else the one silent longest */
        if (e->frames < victim->frames ||
            (e->frames == victim->frames && e->last_us < victim->last_us)) {
            victim = e;
        }
    }
    if (!h) {
        h = victim;
        *h = (sniff_home_t){ .home = f->home };
    }
    h->frames++;
    h->devilink += to_or_from_cc(f);
    h->last_us = t;
    if (h->frames < HOME_FRAMES || h->devilink < HOME_DEVILINK || h->home == s->home) {
        return 0;
    }
    if (!s->home) {
        s->home = h->home;
        return SNIFF_EV_HOME;
    }
    if (!s->home_manual && !s->other_home && !damaged_copy(h->home, s->home)) {
        s->other_home = h->home;
        return SNIFF_EV_CONFLICT;
    }
    return 0;
}

void sniff_set_home(sniff_t *s, uint32_t home)
{
    if (home != s->home) {
        drop_nodes(s);
        s->key_ok = false;
        memset(s->keys, 0, sizeof(s->keys));
    }
    s->home = home;
    s->home_manual = home != 0;
    s->other_home = 0;
}

/* ---- 2. the key --------------------------------------------------------- */

static bool mac_holds(const uint8_t *key, const uint8_t *payload, size_t len)
{
    size_t from;
    return dl_auth(key, payload, len, &from) == ZW_AUTH_OK;
}

static uint32_t score_key(sniff_t *s, sniff_key_t *k, const uint8_t *payload, size_t len)
{
    if (mac_holds(k->key, payload, len)) {
        inc(&k->pass);
    } else {
        inc(&k->fail);
    }
    if (k->pass >= KEY_PASSES) {
        memcpy(s->key, k->key, DL_KEY_LEN);
        s->key_ok = true;
        memset(s->keys, 0, sizeof(s->keys));
        return SNIFF_EV_KEY;
    }
    if (!k->pass && k->fail >= KEY_FAILS && !k->manual) {
        k->used = false;
    }
    return 0;
}

/* Tests a PDU on every candidate, and keeps it for those still to come. */
static uint32_t test_keys(sniff_t *s, const uint8_t *payload, size_t len)
{
    if (s->key_ok) {
        return 0;
    }
    s->pdu[s->pdu_at].len = (uint8_t)len;
    memcpy(s->pdu[s->pdu_at].data, payload, len);
    s->pdu_at = (s->pdu_at + 1) % SNIFF_PDUS;
    for (int i = 0; i < SNIFF_KEYS && !s->key_ok; i++) {
        if (s->keys[i].used && score_key(s, &s->keys[i], payload, len)) {
            return SNIFF_EV_KEY;
        }
    }
    return 0;
}

static uint32_t add_key(sniff_t *s, const uint8_t *key, bool manual)
{
    int use = -1;
    for (int i = 0; i < SNIFF_KEYS; i++) {
        sniff_key_t *k = &s->keys[i];
        if (k->used && memcmp(k->key, key, DL_KEY_LEN) == 0) {
            k->manual |= manual;
            return 0;
        }
        if (k->manual && !manual) {
            continue;
        }
        /* a free entry, else the one that has failed most */
        if (use < 0 || (s->keys[use].used &&
                        (!k->used || k->fail - 32 * k->pass >
                                     s->keys[use].fail - 32 * s->keys[use].pass))) {
            use = i;
        }
    }
    if (use < 0) {
        return 0;
    }
    sniff_key_t *k = &s->keys[use];
    *k = (sniff_key_t){ .used = true, .manual = manual };
    memcpy(k->key, key, DL_KEY_LEN);
    for (int i = 0; i < SNIFF_PDUS && k->used && !s->key_ok; i++) {
        if (s->pdu[i].len && score_key(s, k, s->pdu[i].data, s->pdu[i].len)) {
            return SNIFF_EV_KEY;
        }
    }
    return 0;
}

/*
 * A key frame that fails its checksum by one bit. The checksum tells which bit
 * of a byte is wrong but not which byte, so there are up to 17 keys it may
 * have carried, one per key byte and one for a flip outside the key. The MACs
 * of other frames then tell which is right, and re-including the device once
 * more is not needed.
 */
static uint32_t damaged_key(sniff_t *s, const uint8_t *raw, size_t len, int64_t t)
{
    uint8_t buf[ZW_FRAME_MAX];
    if (s->key_ok || !s->home || len < ZW_FRAME_MIN || len > sizeof(buf)) {
        return 0;
    }
    uint8_t wrong = zw_checksum(raw, len - 1) ^ raw[len - 1];
    if (!wrong || (wrong & (wrong - 1))) {
        return 0;
    }
    uint32_t ev = 0;
    memcpy(buf, raw, len);
    for (size_t i = 0; i < len && !s->key_ok; i++) {
        buf[i] ^= wrong;
        zw_frame_t f;
        const uint8_t *key;
        if (zw_parse_frame(buf, len, &f) && f.home == s->home && f.src == ZW_OWN_NODE &&
            (key = dl_key_exchange(f.payload, f.payload_len)) != NULL) {
            s->key_heard_us = t;
            ev |= SNIFF_EV_KEY_HEARD | add_key(s, key, false);
        }
        buf[i] ^= wrong;
    }
    return ev;
}

uint32_t sniff_set_key(sniff_t *s, const uint8_t key[DL_KEY_LEN])
{
    if (s->key_ok && memcmp(s->key, key, DL_KEY_LEN) == 0) {
        return SNIFF_EV_KEY;
    }
    s->key_ok = false;
    for (int i = 0; i < SNIFF_KEYS; i++) {
        s->keys[i].used &= !s->keys[i].manual;      /* one typed key at a time */
    }
    return add_key(s, key, true);
}

sniff_key_state_t sniff_key_state(const sniff_t *s)
{
    if (s->key_ok) {
        return SNIFF_KEY_PROVEN;
    }
    for (int i = 0; i < SNIFF_KEYS; i++) {
        if (s->keys[i].used) {
            return SNIFF_KEY_CHECKING;
        }
    }
    return SNIFF_KEY_NONE;
}

/* ---- 3. the nodes ------------------------------------------------------- */

const sniff_node_t *sniff_find(const sniff_t *s, uint8_t id)
{
    for (int i = 0; id && i < SNIFF_NODES; i++) {
        if (s->nodes[i].id == id) {
            return &s->nodes[i];
        }
    }
    return NULL;
}

static int votes(const sniff_node_t *n)
{
    return n->ft_votes + n->rs_votes;
}

/* A node's entry, made if need be. A full table gives up the entry with the
 * fewest votes: a number that a corrupt frame made up. */
static sniff_node_t *node(sniff_t *s, uint8_t id, int64_t t)
{
    if (id < 2 || id > ZW_NODE_MAX) {
        return NULL;
    }
    sniff_node_t *n = (sniff_node_t *)sniff_find(s, id);
    if (!n) {
        n = &s->nodes[0];
        for (int i = 0; i < SNIFF_NODES; i++) {
            if (!s->nodes[i].id) {
                n = &s->nodes[i];
                break;
            }
            if (votes(&s->nodes[i]) < votes(n)) {
                n = &s->nodes[i];
            }
        }
        if (n->id && n->kind != SNIFF_UNKNOWN) {
            return NULL;
        }
        int at = (int)(n - s->nodes);
        *n = (sniff_node_t){ .id = id, .first_us = t, .on = -1 };
        memset(s->match[at], 0, sizeof(s->match[at]));
        for (int i = 0; i < SNIFF_NODES; i++) {
            memset(&s->match[i][at], 0, sizeof(s->match[i][at]));
        }
    }
    n->last_us = t;
    return n;
}

static uint32_t vote(sniff_node_t *n, sniff_kind_t kind, int64_t t)
{
    if (n->kind == SNIFF_UNKNOWN && t - n->vote_us > GONE_US) {
        n->ft_votes = 0;
        n->rs_votes = 0;
    }
    n->vote_us = t;
    inc(kind == SNIFF_FT ? &n->ft_votes : &n->rs_votes);
    int f = n->ft_votes, r = n->rs_votes;
    sniff_kind_t k = f >= KIND_VOTES && f >= KIND_RATIO * r ? SNIFF_FT :
                     r >= KIND_VOTES && r >= KIND_RATIO * f ? SNIFF_RS : SNIFF_UNKNOWN;
    if (k == SNIFF_UNKNOWN || k == n->kind) {
        return 0;
    }
    n->kind = k;
    return SNIFF_EV_NODE;
}

/*
 * An RS that is removed and added again gets a new node number, but the CC
 * keeps its id, which is the FLAG in its requests. So an RS with the FLAG of
 * another one that has been silent since is that device, in the same room.
 */
static uint32_t reincluded(sniff_t *s, sniff_node_t *n, int64_t t)
{
    if (n->kind != SNIFF_RS || n->flag_seen < 2 || n->replaced_by) {
        return 0;
    }
    uint32_t ev = 0;
    for (int i = 0; i < SNIFF_NODES; i++) {
        sniff_node_t *o = &s->nodes[i];
        if (!o->id || o == n || o->kind != SNIFF_RS || o->replaced_by || o->flag_seen < 2 ||
            o->flag != n->flag) {
            continue;
        }
        /* both can be live for a moment around the change */
        if (o->sent_us >= n->first_us && t - o->sent_us < GONE_US) {
            continue;
        }
        o->replaced_by = n->id;
        if (!n->partner && o->partner) {
            n->partner = o->partner;
            n->how = o->how;
            ev |= SNIFF_EV_PAIR;
        }
        if (n->on < 0) {
            n->on = o->on;
        }
        if (!n->setpoint) {
            n->setpoint = o->setpoint;
            n->min = o->min;
            n->max = o->max;
        }
        ev |= SNIFF_EV_NODE;
    }
    return ev;
}

void sniff_restore(sniff_t *s, uint32_t home, bool home_manual, const uint8_t *proven_key)
{
    s->home = home;
    s->home_manual = home_manual;
    if (proven_key) {
        memcpy(s->key, proven_key, DL_KEY_LEN);
        s->key_ok = true;
    }
}

void sniff_restore_node(sniff_t *s, uint8_t id, sniff_kind_t kind, uint8_t flag)
{
    sniff_node_t *n = node(s, id, 1);
    if (n && kind != SNIFF_UNKNOWN) {
        n->kind = kind;
        *(kind == SNIFF_FT ? &n->ft_votes : &n->rs_votes) = KIND_RATIO;
        n->flag = flag;
        n->flag_seen = kind == SNIFF_RS ? 2 : 0;
        n->last_us = 0;
    }
}

void sniff_restore_pair(sniff_t *s, uint8_t rs, uint8_t ft)
{
    sniff_node_t *n = (sniff_node_t *)sniff_find(s, rs);
    if (n && ft) {
        n->partner = ft;
        n->how = SNIFF_PAIR_FLOOR;
    }
}

/* ---- 4. the rooms ------------------------------------------------------- */

static bool take_partner(sniff_t *s, sniff_node_t *rs, sniff_node_t *ft, sniff_how_t how,
                         int64_t t)
{
    if (rs->partner == ft->id) {
        if (how > rs->how) {
            rs->how = how;
        }
        return false;
    }
    if (rs->partner) {
        /* A press is cause and effect, so it overrules what was known;
         * matching temperatures only replace a partner that has gone. */
        const sniff_node_t *old = sniff_find(s, rs->partner);
        if (how != SNIFF_PAIR_BUTTON && old && t - old->last_us < GONE_US) {
            return false;
        }
    }
    for (int i = 0; i < SNIFF_NODES; i++) {
        sniff_node_t *o = &s->nodes[i];
        if (o->id && o != rs && o->partner == ft->id && !o->replaced_by) {
            if (how != SNIFF_PAIR_BUTTON && t - o->last_us < GONE_US) {
                return false;       /* it has a room already */
            }
            o->partner = 0;
            o->how = SNIFF_PAIR_NONE;
        }
    }
    rs->partner = ft->id;
    rs->how = how;
    return true;
}

const sniff_node_t *sniff_best_match(const sniff_t *s, uint8_t rs, sniff_match_t *m)
{
    const sniff_node_t *r = sniff_find(s, rs), *best = NULL;
    if (!r) {
        return NULL;
    }
    const sniff_match_t *row = s->match[r - s->nodes];
    int top = 0;
    for (int i = 0; i < SNIFF_NODES; i++) {
        int score = row[i].hits - 2 * row[i].misses;
        if (s->nodes[i].id && s->nodes[i].kind == SNIFF_FT && row[i].hits && score > top) {
            top = score;
            best = &s->nodes[i];
            *m = row[i];
        }
    }
    return best;
}

/*
 * The CC tells each RS its own room's floor temperature, which it got from
 * that room's FT. So the value an RS is served, `v`, is compared with what
 * every FT last reported. One agreement means little when floors are at
 * similar temperatures; the right FT agrees every time, through changes.
 */
static uint32_t served_floor(sniff_t *s, sniff_node_t *rs, int16_t v, int64_t t)
{
    if (!dl_temp_ok(v)) {
        return 0;
    }
    sniff_match_t *row = s->match[rs - s->nodes];
    bool new_v = v != rs->served;
    for (int i = 0; i < SNIFF_NODES; i++) {
        const sniff_node_t *ft = &s->nodes[i];
        if (!ft->id || ft->kind != SNIFF_FT || !ft->temp || t - ft->temp_us > REPORT_FRESH_US ||
            ft->asked_us > ft->temp_us) {
            continue;       /* what the CC has from it isn't known */
        }
        /* the same two values as last time say nothing new */
        if (!new_v && ft->change_us < rs->served_us) {
            continue;
        }
        sniff_match_t *m = &row[i];
        if (v == ft->temp || (v == ft->prev_temp && t - ft->temp_us < REPORT_RACE_US)) {
            if (!m->hits || m->last != v) {
                inc(&m->values);
            }
            inc(&m->hits);
            m->last = v;
        } else {
            inc(&m->misses);
        }
        if (m->hits == 255 || m->misses == 255) {
            m->hits /= 2;
            m->misses /= 2;
        }
    }
    rs->served = v;
    rs->served_us = t;
    if (rs->kind != SNIFF_RS || rs->replaced_by) {
        return 0;
    }

    /* Enough agreement over enough different values, at least 80 % of the
     * time, and every other FT at most half as good. */
    for (int i = 0; i < SNIFF_NODES; i++) {
        sniff_match_t *m = &row[i];
        if (!s->nodes[i].id || m->hits < MATCH_HITS || m->values < MATCH_VALUES ||
            m->hits < 4 * m->misses) {
            continue;
        }
        bool clear = true;
        for (int j = 0; j < SNIFF_NODES && clear; j++) {
            const sniff_match_t *o = &row[j];
            int tries = o->hits + o->misses;
            if (j != i && s->nodes[j].id && o->hits >= 2 &&
                t - s->nodes[j].last_us < GONE_US &&
                (2 * o->hits > tries || 2 * o->hits > m->hits)) {
                clear = false;
            }
        }
        if (clear && take_partner(s, rs, &s->nodes[i], SNIFF_PAIR_FLOOR, t)) {
            return SNIFF_EV_PAIR;
        }
    }
    return 0;
}

/*
 * The other way: a new setpoint at an RS makes the CC write to that room's FT
 * at once, outside the 4-minute cycle, with register 0x7021. One press
 * followed by exactly one such push is a vote, and two that agree settle it.
 */
static uint32_t close_press(sniff_t *s, int64_t t)
{
    if (!s->press.rs || t - s->press.t_us <= PRESS_MAX_US) {
        return 0;
    }
    sniff_node_t *rs = (sniff_node_t *)sniff_find(s, s->press.rs);
    sniff_node_t *ft = (sniff_node_t *)sniff_find(s, s->press.ft);
    bool good = rs && ft && !s->press.spoiled;
    s->press.rs = 0;
    if (!good) {
        return 0;
    }
    if (rs->btn_ft != ft->id) {
        rs->btn_ft = ft->id;
        rs->btn_votes = 0;
    }
    inc(&rs->btn_votes);
    if (rs->btn_votes < PRESS_VOTES || rs->kind != SNIFF_RS || ft->kind != SNIFF_FT) {
        return 0;
    }
    return take_partner(s, rs, ft, SNIFF_PAIR_BUTTON, t) ? SNIFF_EV_PAIR : 0;
}

static uint32_t press(sniff_t *s, uint8_t rs, int64_t t)
{
    uint32_t ev = close_press(s, t);
    if (s->press.rs && s->press.rs != rs) {
        /* two rooms at once: which push is whose can't be told */
        s->press.spoiled = true;
        s->press.t_us = t;
        return ev;
    }
    s->press.rs = rs;
    s->press.ft = 0;
    s->press.spoiled = false;
    s->press.t_us = t;
    return ev;
}

/* Another RS is talking to the CC meanwhile: it may have been pressed too,
 * with its own request missed. */
static void other_rs(sniff_t *s, uint8_t rs)
{
    if (s->press.rs && s->press.rs != rs) {
        s->press.spoiled = true;
    }
}

static void pushed(sniff_t *s, uint8_t ft, int64_t t)
{
    if (!s->press.rs) {
        return;
    }
    if (t - s->press.t_us < PRESS_MIN_US || (s->press.ft && s->press.ft != ft)) {
        s->press.spoiled = true;    /* a boot walk, or a house-wide change */
    }
    s->press.ft = ft;
}

/* ---- the registers ------------------------------------------------------ */

static uint32_t set16(int16_t *field, uint16_t v)
{
    if (!dl_temp_ok((int16_t)v) || *field == (int16_t)v) {
        return 0;
    }
    *field = (int16_t)v;
    return SNIFF_EV_SETTING;
}

/* The CC's answer to an RS: the room's state as the CC has it. */
static uint32_t served(sniff_t *s, sniff_node_t *rs, const dl_reg_t *v, int n, int64_t t)
{
    uint32_t ev = 0;
    bool off = false, hold = false;
    for (int i = 0; i < n; i++) {
        off |= v[i].id == DL_REG_ROOM_OFF && (v[i].value & DL_ROOM_OFF);
        hold |= v[i].id == DL_REG_RS_LOCK && v[i].value == 2;
    }
    for (int i = 0; i < n; i++) {
        switch (v[i].id) {
        case DL_REG_FLOOR_TEMP:
            ev |= served_floor(s, rs, (int16_t)v[i].value, t);
            break;
        case DL_REG_ROOM_OFF:
            /* settings count only from frames the MAC proves */
            if (s->key_ok && (v[i].value == 0 || v[i].value == DL_ROOM_OFF) && rs->on != !off) {
                rs->on = !off;
                ev |= SNIFF_EV_SETTING;
            }
            break;
        case DL_REG_SETPOINT:
            /* off or held, it is 7.00 C and not the user's */
            if (s->key_ok && !off && !hold) {
                ev |= set16(&rs->setpoint, v[i].value);
            }
            break;
        case DL_REG_MIN_LIMIT:
            ev |= s->key_ok ? set16(&rs->min, v[i].value) : 0;
            break;
        case DL_REG_MAX_LIMIT:
            ev |= s->key_ok ? set16(&rs->max, v[i].value) : 0;
            break;
        default:
            break;
        }
    }
    return ev;
}

static int block_width(const uint16_t *ids, int n)
{
    int w = 0;
    for (int i = 0; i < n; i++) {
        w += dl_reg_width(ids[i]);
    }
    return w;
}

/* An answer to an RS whose request was missed, by its width. */
static int decode_orphan(const dl_pdu_t *p, dl_reg_t *out)
{
    const struct { const uint16_t *ids; int n; } blocks[] = {
        { s_full_block, sizeof(s_full_block) / sizeof(s_full_block[0]) },
        { s_report_block, sizeof(s_report_block) / sizeof(s_report_block[0]) },
    };
    for (int b = 0; b < 2; b++) {
        if ((int)p->data_len != block_width(blocks[b].ids, blocks[b].n)) {
            continue;
        }
        const uint8_t *d = p->data;
        for (int i = 0; i < blocks[b].n; i++) {
            int w = dl_reg_width(blocks[b].ids[i]);
            out[i].id = blocks[b].ids[i];
            out[i].value = w == 1 ? d[0] : (uint16_t)(d[0] << 8 | d[1]);
            d += w;
        }
        return blocks[b].n;
    }
    return 0;
}

static uint32_t from_cc(sniff_t *s, uint8_t dst, const dl_pdu_t *p, int64_t t)
{
    sniff_node_t *n = node(s, dst, t);
    if (!n) {
        return 0;
    }
    uint32_t ev = 0;
    if (p->type == DL_TYPE_REQ) {
        dl_pair_request(&s->pair, ZW_OWN_NODE, dst, p);
        for (int i = 0; i < p->nwrite; i++) {
            if (p->writes[i].id == DL_REG_DEMAND) {
                ev |= vote(n, SNIFF_FT, t);
            } else if (p->writes[i].id == DL_REG_PUSH) {
                pushed(s, dst, t);
            }
        }
        for (int i = 0; i < p->nread; i++) {
            if (p->reads[i] == DL_REG_FLOOR_TEMP) {
                n->asked_us = t;
            }
        }
        return ev;
    }
    /* Only an RS asks the CC for anything. */
    other_rs(s, dst);
    dl_reg_t v[DL_REGS_MAX];
    int k = dl_pair_response(&s->pair, ZW_OWN_NODE, dst, p, v);
    if (p->flag == DL_FLAG_REFUSED) {
        return 0;                   /* a device the CC has deleted */
    }
    ev |= vote(n, SNIFF_RS, t);
    if (k < 0) {
        k = decode_orphan(p, v);
    }
    return ev | served(s, n, v, k, t);
}

static uint32_t to_cc(sniff_t *s, uint8_t src, const dl_pdu_t *p, int64_t t)
{
    sniff_node_t *n = node(s, src, t);
    if (!n) {
        return 0;
    }
    uint32_t ev = 0;
    if (p->type == DL_TYPE_RSP) {
        dl_reg_t v[DL_REGS_MAX];
        int k = dl_pair_response(&s->pair, src, ZW_OWN_NODE, p, v);
        for (int i = 0; i < k; i++) {
            int16_t c = (int16_t)v[i].value;
            if (v[i].id == DL_REG_FT_FEEDBACK) {
                ev |= vote(n, SNIFF_FT, t);
            } else if (v[i].id == DL_REG_FLOOR_TEMP) {
                ev |= vote(n, SNIFF_FT, t);
                if (dl_temp_ok(c)) {
                    if (c != n->temp) {
                        n->change_us = t;
                    }
                    n->prev_temp = n->temp;
                    n->temp = c;
                    n->temp_us = t;
                }
            }
        }
        return ev;
    }

    other_rs(s, src);
    dl_pair_request(&s->pair, src, ZW_OWN_NODE, p);
    ev |= vote(n, SNIFF_RS, t);
    if (n->flag_seen && n->flag == p->flag) {
        inc(&n->flag_seen);
    } else {
        n->flag = p->flag;
        n->flag_seen = 1;
    }
    for (int i = 0; i < p->nwrite; i++) {
        const dl_reg_t *w = &p->writes[i];
        if (w->id == DL_REG_ROOM_TEMP && dl_temp_ok((int16_t)w->value)) {
            n->temp = (int16_t)w->value;
            n->temp_us = t;
        } else if (w->id == DL_REG_SETPOINT) {
            ev |= press(s, src, t);
            ev |= s->key_ok ? set16(&n->setpoint, w->value) : 0;
        }
    }
    ev |= reincluded(s, n, t);
    n->sent_us = t;
    return ev;
}

/* ---- the frames --------------------------------------------------------- */

/* A retry, or the same frame on another leg of its route: these agree in
 * everything but the hop, which zw_parse_frame() has taken off. */
static bool repeat(sniff_t *s, const zw_frame_t *f, int64_t t)
{
    uint32_t h = 2166136261u;       /* FNV-1a */
    const uint8_t head[] = { f->src, f->dst, zw_seq(f), (uint8_t)f->payload_len };
    for (size_t i = 0; i < sizeof(head); i++) {
        h = (h ^ head[i]) * 16777619u;
    }
    for (size_t i = 0; i < f->payload_len; i++) {
        h = (h ^ f->payload[i]) * 16777619u;
    }
    for (size_t i = 0; i < sizeof(s->recent) / sizeof(s->recent[0]); i++) {
        if (s->recent[i].t_us && s->recent[i].hash == h && t - s->recent[i].t_us < REPEAT_US) {
            return true;
        }
    }
    s->recent[s->recent_at].hash = h;
    s->recent[s->recent_at].t_us = t;
    s->recent_at = (s->recent_at + 1) % (sizeof(s->recent) / sizeof(s->recent[0]));
    return false;
}

static const uint8_t *s_repair_key;     /* zw_repair_frame()'s callback has no argument */

static zw_auth_t repair_auth(const uint8_t *payload, size_t len, size_t *from)
{
    return dl_auth(s_repair_key, payload, len, from);
}

uint32_t sniff_frame(sniff_t *s, const uint8_t *raw, size_t len, int rssi_dbm, int64_t t)
{
    uint32_t ev = close_press(s, t);
    uint8_t buf[ZW_FRAME_MAX];
    zw_frame_t f;
    bool good = zw_parse_frame(raw, len, &f);
    if (!good) {
        s->bad++;
        if (!s->key_ok) {
            return ev | damaged_key(s, raw, len, t);
        }
        /* With the key known, a single wrong bit can be put back. */
        zw_repair_t rep;
        if (!s->home || len > sizeof(buf)) {
            return ev;
        }
        memcpy(buf, raw, len);
        s_repair_key = s->key;
        if (!zw_repair_frame(buf, len, s->home, repair_auth, &rep) ||
            !zw_parse_frame(buf, len, &f)) {
            return ev;
        }
        s->repaired++;
    } else {
        ev |= count_home(s, &f, t);
    }

    /* The key may be sent before the home ID is settled. The MACs of the
     * home that is then accepted decide whether it is the right one. */
    const uint8_t *key = f.src == ZW_OWN_NODE ? dl_key_exchange(f.payload, f.payload_len) : NULL;
    if (key && !s->key_ok && (!s->home || f.home == s->home)) {
        s->key_heard_us = t;
        ev |= SNIFF_EV_KEY_HEARD | add_key(s, key, false);
    }
    if (!s->home || f.home != s->home) {
        return ev;
    }
    s->good += good;
    if (dl_from_cc(&f)) {
        s->cc_us = t;
    }
    if (!zw_routed(&f) && f.src != ZW_OWN_NODE) {
        sniff_node_t *n = (sniff_node_t *)sniff_find(s, f.src);
        if (n) {
            n->rssi = (int8_t)rssi_dbm;
        }
    }
    if (!f.payload_len || !to_or_from_cc(&f) || repeat(s, &f, t)) {
        return ev;
    }

    dl_pdu_t p;
    dl_err_t e = dl_parse_pdu(s->key_ok ? s->key : NULL, f.payload, f.payload_len, &p);
    if (s->key_ok) {
        s->mac_ok += e == DL_OK;
        s->mac_bad += e == DL_BAD_MAC;
    }
    if (e != DL_OK) {
        return ev;
    }
    ev |= test_keys(s, f.payload, f.payload_len);
    return ev | (f.src == ZW_OWN_NODE ? from_cc(s, f.dst, &p, t) : to_cc(s, f.src, &p, t));
}

uint32_t sniff_tick(sniff_t *s, int64_t now)
{
    return close_press(s, now);
}
