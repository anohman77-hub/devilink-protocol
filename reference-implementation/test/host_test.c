/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * The PC test of everything that is plain C: frames, PDUs and MACs against
 * vectors from macverify.py, single-bit repair, the transmit encodings, routes,
 * the lost-RS answers, the controller's rules, and the sniffer against a
 * simulated network. No hardware and no ESP-IDF; see the README for the
 * command. Prints one line per part and returns 0 if all is well.
 *
 *     host_test [days [first]]   simulated days of the sniffer test, default 100,
 *                                and the first one's number, to split a long run
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ctl_rules.h"
#include "devilink.h"
#include "radio_chips.h"
#include "sniffer.h"
#include "vectors.h"
#include "zw_internal.h"
#include "zwnet.h"

int64_t  stub_now_us = 1000000;     /* esp_timer_get_time()'s */
uint32_t zw_home = VEC_HOME;

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define OTHER_HOME  0xBADC0DE5u         /* a neighbour's network */

static int s_checks, s_failed;

static bool check(bool ok, const char *file, int line, const char *fmt, ...)
{
    s_checks++;
    if (!ok && ++s_failed <= 30) {
        va_list ap;
        va_start(ap, fmt);
        printf("  FAILED %s:%d: ", file, line);
        vprintf(fmt, ap);
        printf("\n");
        va_end(ap);
    }
    return ok;
}
#define CHECK(ok, ...) check((ok), "host_test.c", __LINE__, __VA_ARGS__)

static void part(const char *name)
{
    static int checks, failed;
    printf("%-4s %-28s %d checks\n", s_failed == failed ? "ok" : "BAD", name, s_checks - checks);
    checks = s_checks;
    failed = s_failed;
}

/* A small repeatable random generator (xorshift64*). */
static uint64_t s_rng;
static uint32_t rnd(uint32_t below)
{
    s_rng ^= s_rng >> 12;
    s_rng ^= s_rng << 25;
    s_rng ^= s_rng >> 27;
    return (uint32_t)((s_rng * 2685821657736338717ull) >> 33) % below;
}
static bool chance(int percent) { return (int)rnd(100) < percent; }

/* ---- frames, PDUs, MAC -------------------------------------------------- */

static void test_mac(void)
{
    for (int i = 0; i < COUNT(VEC_MAC); i++) {
        uint8_t m[4];
        dl_mac(VEC_KEY, VEC_MAC[i].body, VEC_MAC[i].len, m);
        CHECK(memcmp(m, VEC_MAC[i].mac, 4) == 0, "MAC over %d bytes", VEC_MAC[i].len);
    }
    uint8_t k[16];
    CHECK(dl_key_from_hex("00112233445566778899aaBBccDDeeFF", k) && !memcmp(k, VEC_KEY, 16),
          "key from hex");
    CHECK(!dl_key_from_hex("00112233445566778899aaBBccDDeeF", k), "31 digits taken");
    CHECK(!dl_key_from_hex("00112233445566778899aaBBccDDeeFg", k), "a non-digit taken");
    part("MAC");
}

static void test_frames(void)
{
    zw_frame_t f;
    uint8_t b[64];
    size_t n;

    /* the specification's request, ACK, routed request and routed ACK, rebuilt */
    CHECK(zw_parse_frame(VEC_FRAME[0].frame, VEC_FRAME[0].len, &f) && f.src == 1 && f.dst == 2 &&
          zw_seq(&f) == 1 && f.home == VEC_HOME && dl_from_cc(&f), "request");
    n = zw_build_singlecast(b, sizeof(b), VEC_HOME, 1, 2, 1, ZW_FC1_ACK_REQ, f.payload,
                            f.payload_len);
    CHECK(n == VEC_FRAME[0].len && !memcmp(b, VEC_FRAME[0].frame, n), "request rebuilt");
    n = zw_build_ack(b, sizeof(b), VEC_HOME, 2, 1, 1);
    CHECK(n == VEC_FRAME[1].len && !memcmp(b, VEC_FRAME[1].frame, n), "ACK rebuilt");
    for (int i = 2; i < 4; i++) {
        CHECK(zw_parse_frame(VEC_FRAME[i].frame, VEC_FRAME[i].len, &f) && f.has_route &&
              f.nrep == 1 && f.route[0] == 2 && !dl_from_cc(&f), "routed frame %d", i);
        n = zw_build_routed(b, sizeof(b), VEC_HOME, f.src, f.dst, zw_seq(&f),
                            f.fc1 & (ZW_FC1_ACK_REQ | ZW_FC1_LOW_POWER), f.rflags, f.nrep, f.hop,
                            f.route, f.payload, f.payload_len);
        CHECK(n == VEC_FRAME[i].len && !memcmp(b, VEC_FRAME[i].frame, n),
              "routed frame %d rebuilt", i);
    }
    uint8_t tx, rx;
    zw_parse_frame(VEC_FRAME[2].frame, VEC_FRAME[2].len, &f);
    CHECK(zw_route_leg(&f, &tx, &rx) && tx == 2 && rx == 8, "routed request's leg %d->%d", tx, rx);

    /* a conversation, decoded with and without the key */
    for (int keyed = 0; keyed < 2; keyed++) {
        dl_pairer_t p = { 0 };
        for (int i = 0; i < COUNT(VEC_TALK); i++) {
            char line[400];
            dl_describe(line, sizeof(line), keyed ? VEC_KEY : NULL, &p, VEC_TALK[i].frame,
                        VEC_TALK[i].len);
            CHECK(!strcmp(line, VEC_TALK[i].line), "decoded as\n    %s\n  not\n    %s", line,
                  VEC_TALK[i].line);
        }
    }
    dl_pdu_t pdu;
    uint8_t wrong[16];
    memcpy(wrong, VEC_KEY, 16);
    wrong[15] ^= 1;
    zw_parse_frame(VEC_FRAME[0].frame, VEC_FRAME[0].len, &f);
    CHECK(dl_parse_pdu(wrong, f.payload, f.payload_len, &pdu) == DL_BAD_MAC, "wrong key taken");
    part("frames and PDUs");
}

static zw_auth_t vec_auth(const uint8_t *p, size_t len, size_t *from)
{
    return dl_auth(VEC_KEY, p, len, from);
}

/* Every single-bit error in every frame: put back exactly, or left alone. */
static void test_repair(void)
{
    int fixed = 0, left = 0;
    for (int i = 0; i < COUNT(VEC_TALK); i++) {
        for (int bit = 0; bit < VEC_TALK[i].len * 8; bit++) {
            uint8_t b[64];
            zw_repair_t r;
            memcpy(b, VEC_TALK[i].frame, VEC_TALK[i].len);
            b[bit / 8] ^= 0x80 >> (bit % 8);
            if (!zw_repair_frame(b, VEC_TALK[i].len, VEC_HOME, vec_auth, &r)) {
                left++;
                int at = bit / 8;       /* source, frame control, destination, checksum */
                CHECK((at >= 4 && at <= 8 && at != 7) || at == VEC_TALK[i].len - 1,
                      "a flip in byte %d was not repaired", at);
                continue;
            }
            fixed++;
            CHECK(!memcmp(b, VEC_TALK[i].frame, VEC_TALK[i].len), "repaired to another frame");
        }
    }
    CHECK(left == COUNT(VEC_TALK) * 5 * 8, "%d repaired, %d left", fixed, left);
    /* two bits wrong: never "repaired" into something else */
    s_rng = 7;
    for (int n = 0; n < 20000; n++) {
        int i = rnd(COUNT(VEC_TALK)), bits = VEC_TALK[i].len * 8;
        uint8_t b[64];
        zw_repair_t r;
        memcpy(b, VEC_TALK[i].frame, VEC_TALK[i].len);
        int x = rnd(bits), y = rnd(bits);
        if (x == y) {
            continue;
        }
        b[x / 8] ^= 0x80 >> (x % 8);
        b[y / 8] ^= 0x80 >> (y % 8);
        CHECK(!zw_repair_frame(b, VEC_TALK[i].len, VEC_HOME, vec_auth, &r),
              "two wrong bits (%d, %d) repaired", x, y);
    }
    part("single-bit repair");
}

/* ---- transmit encodings ------------------------------------------------- */

static void test_chips(void)
{
    static const struct { uint8_t in, out[5]; } vec[] = {
        { 0x80, { 0xF8, 0x00, 0x00, 0x00, 0x00 } },
        { 0x01, { 0x00, 0x00, 0x00, 0x00, 0x1F } },
        { 0x55, { 0x07, 0xC1, 0xF0, 0x7C, 0x1F } },
        { 0xA5, { 0xF8, 0x3E, 0x00, 0x7C, 0x1F } },
    };
    uint8_t all[256], chips[1280];
    for (int i = 0; i < COUNT(vec); i++) {
        radio_chips5(&vec[i].in, 1, chips);
        CHECK(!memcmp(chips, vec[i].out, 5), "%02x at 5x", vec[i].in);
    }
    for (int i = 0; i < 256; i++) {
        all[i] = (uint8_t)i;
    }
    radio_chips5(all, 256, chips);
    for (int c = 0; c < 256 * 40; c++) {
        int bit = c / 5;
        CHECK((chips[c / 8] >> (7 - c % 8) & 1) == (all[bit / 8] >> (7 - bit % 8) & 1),
              "chip %d", c);
    }

    /* 0xA5 after a lead-in: 0 for 1500 | 1 | 0 | 1 | 00 | 1 | 0 | 1 */
    static const uint32_t want[] = {
        RADIO_SYM(1500, 0, 250, 1), RADIO_SYM(250, 0, 250, 1),
        RADIO_SYM(500, 0, 250, 1), RADIO_SYM(250, 0, 250, 1),
    };
    uint32_t sym[RADIO_ASYNC_SYMBOLS_MAX];
    uint8_t a5 = 0xA5;
    int last = -1;
    CHECK(radio_async_symbols(&a5, 1, 1500, 250, sym, COUNT(sym), &last) == 4 &&
          !memcmp(sym, want, sizeof(want)) && last == 1, "0xA5 as symbols");
    /* random data and long runs, read back at the middle of each bit */
    s_rng = 3;
    for (int n = 0; n < 500; n++) {
        uint8_t d[75];
        size_t len = 1 + rnd(sizeof(d));
        for (size_t i = 0; i < len; i++) {
            d[i] = n % 3 ? (uint8_t)rnd(256) : n % 2 ? 0x00 : 0xFF;
        }
        size_t ns = radio_async_symbols(d, len, 1500, 250, sym, COUNT(sym), &last), bit = 0;
        uint64_t at = 0;
        bool ok = ns > 0;
        for (size_t s = 0; s < 2 * ns; s++) {
            uint32_t half = sym[s / 2] >> (16 * (s % 2)), dur = half & 0x7FFF;
            ok &= dur > 0;
            for (; bit < len * 8 && 1500 + bit * 250 + 125 < at + dur; bit++) {
                ok &= (int)(half >> 15 & 1) == (d[bit / 8] >> (7 - bit % 8) & 1);
            }
            at += dur;
        }
        CHECK(ok && bit == len * 8 && at == 1500 + len * 2000, "symbols of %u bytes",
              (unsigned)len);
    }
    memset(all, 0x55, 75);
    size_t most = radio_async_symbols(all, 75, 1500, 250, sym, COUNT(sym), &last);
    CHECK(most > 0 && most <= COUNT(sym), "the longest frame doesn't fit");
    CHECK(radio_async_symbols(all, 75, 1500, 250, sym, 100, &last) == 0, "overran its buffer");
    part("transmit encodings");
}

/* ---- routes and the lost RS --------------------------------------------- */

static size_t dl_frame(uint8_t *out, uint8_t src, uint8_t dst, uint8_t seq, uint8_t nrep,
                       uint8_t hop, bool inbound, const uint8_t *route)
{
    static const uint8_t pl[] = { 0x91, 0x00, 0x02, 0x10 };
    if (!nrep) {
        return zw_build_singlecast(out, 64, VEC_HOME, src, dst, seq, ZW_FC1_ACK_REQ, pl, 4);
    }
    return zw_build_routed(out, 64, VEC_HOME, src, dst, seq, ZW_FC1_ACK_REQ,
                           inbound ? ZW_RFLAG_INBOUND | ZW_RFLAG_ACK : 0, nrep, hop, route, pl,
                           inbound ? 0 : 4);
}

static void observe(const uint8_t *raw, size_t len)
{
    zw_frame_t f;
    if (CHECK(zw_parse_frame(raw, len, &f), "test frame")) {
        zw_route_observe(&f);
    }
}

static bool has_path(uint8_t node, int nrep, uint8_t r0, uint8_t r1, bool search)
{
    zw_path_t p[ZW_SEARCH_MAX];
    int n = search ? zw_route_search_paths(node, p, ZW_SEARCH_MAX)
                   : zw_route_candidates(node, p, ZW_SEARCH_MAX);
    for (int i = 0; i < n; i++) {
        if (p[i].nrep == nrep && (nrep < 1 || p[i].rep[0] == r0) &&
            (nrep < 2 || p[i].rep[1] == r1)) {
            return true;
        }
    }
    return false;
}

static void test_routes(void)
{
    uint8_t b[64];
    zw_path_t p[ZW_SEARCH_MAX];
    CHECK(zw_route_init() == ESP_OK, "init");
    zw_route_clear();
    CHECK(zw_route_candidates(8, p, 5) == 1 && p[0].nrep == 0, "with nothing known: direct");
    for (int i = 2; i <= 9; i++) {
        i % 2 ? zw_set_member(i, true) : zw_set_listening(i, true);
    }

    /* RS 9 calls through FT 4: the reverse is the way back */
    observe(b, dl_frame(b, 9, 1, 1, 1, 1, false, (uint8_t[]){ 4 }));
    CHECK(has_path(9, 1, 4, 0, false), "RS 9 via 4 was not learned");
    observe(b, dl_frame(b, 9, 1, 2, 2, 2, false, (uint8_t[]){ 6, 4 }));
    CHECK(has_path(9, 2, 4, 6, false), "RS 9 via 4,6 was not learned in reverse");

    /* what was learned before the devices were declared doesn't outlive it */
    zw_route_clear();
    observe(b, dl_frame(b, 9, 1, 1, 1, 1, false, (uint8_t[]){ 77 }));
    observe(b, dl_frame(b, 9, 1, 1, 1, 1, false, (uint8_t[]){ 4 }));
    CHECK(has_path(9, 1, 77, 0, false), "with nothing declared, any route is learned");
    for (int i = 2; i <= 9; i++) {
        i % 2 ? zw_set_member(i, true) : zw_set_listening(i, true);
    }
    CHECK(!has_path(9, 1, 77, 0, false) && has_path(9, 1, 4, 0, false),
          "a route through a node that isn't ours is still used");

    /* the best one first: the one that works */
    zw_path_t via4 = { 1, { 4 } }, direct = { 0, { 0 } };
    zw_route_result(9, &via4, true);
    zw_route_result(9, &direct, false);
    CHECK(zw_route_candidates(9, p, 5) >= 1 && p[0].nrep == 1 && p[0].rep[0] == 4,
          "the working route isn't tried first");

    /* a corrupt frame naming a node that doesn't exist teaches nothing */
    observe(b, dl_frame(b, 9, 1, 3, 1, 1, false, (uint8_t[]){ 99 }));
    observe(b, dl_frame(b, 99, 1, 4, 0, 0, false, NULL));
    CHECK(!has_path(9, 1, 99, 0, false) && !zw_linked(99, 1) && !zw_is_repeater(99),
          "a route through a node that doesn't exist");

    /* a search for an FT: proven links first, never through an RS or itself */
    zw_route_add_neighbours(1, (uint8_t[]){ 0x2A }, 1);        /* 2 4 6 */
    zw_route_add_neighbours(8, (uint8_t[]){ 0x08 }, 1);        /* 4 */
    int n = zw_route_search_paths(8, p, ZW_SEARCH_MAX);
    CHECK(n > 3 && n <= ZW_SEARCH_MAX, "%d routes to try", n);
    CHECK(has_path(8, 1, 4, 0, true) && has_path(8, 1, 2, 0, true), "the search misses a route");
    int first4 = -1, first2 = -1;
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < p[i].nrep; k++) {
            CHECK(p[i].rep[k] % 2 == 0 && p[i].rep[k] != 8, "a route through node %d",
                  p[i].rep[k]);
        }
        if (p[i].nrep == 1 && p[i].rep[0] == 4 && first4 < 0) first4 = i;
        if (p[i].nrep == 1 && p[i].rep[0] == 2 && first2 < 0) first2 = i;
    }
    CHECK(first4 < first2, "the proven link isn't tried first");

    /* kept over a restart */
    stub_now_us += 3600 * 1000000LL;
    zw_route_persist(stub_now_us);
    zw_route_clear();
    CHECK(!has_path(9, 1, 4, 0, false), "clear");
    zw_route_load();
    CHECK(has_path(9, 1, 4, 0, false) && zw_linked(8, 4), "the stored routes were not loaded");
    zw_route_forget(0);
    CHECK(!has_path(9, 1, 4, 0, false), "forget");
    zw_route_clear();
    part("routes");
}

static void same_payload(const uint8_t *got, size_t n, const char *hex, int line)
{
    char s[64] = "";
    for (size_t i = 0; i < n && i < 20; i++) {
        snprintf(s + 3 * i, sizeof(s) - 3 * i, "%02x ", got[i]);
    }
    if (n) {
        s[3 * n - 1] = 0;
    }
    check(!strcmp(s, hex), "host_test.c", line, "built '%s', not '%s'", s, hex);
}
#define SAME(n, hex) same_payload(b, (n), (hex), __LINE__)

/* The exchange of specification section 9.2: RS 3 among nodes 1, 2, 4 and 6. */
static void test_lost_rs(void)
{
    uint8_t b[40], mask[ZWP_MASK_MAX];
    zwp_msg_t m;
    zw_route_clear();
    for (int i = 2; i <= 9; i++) {
        i % 2 ? zw_set_member(i, true) : zw_set_listening(i, true);
    }
    zw_route_add_neighbours(1, (uint8_t[]){ 0x2A }, 1);

    CHECK(zwp_parse((uint8_t[]){ 1, 0x16, 3 }, 3, 3, &m) && m.cmd == ZWP_LOST && m.node == 3,
          "Lost(3)");
    CHECK(!zwp_parse((uint8_t[]){ 1, 0x16, 3 }, 3, 5, &m), "Lost(3) from node 5");
    SAME(zwp_accept_lost(b, sizeof(b)), "01 17 05");
    zw_listening_mask(mask, sizeof(mask));
    SAME(zwp_find_nodes(b, sizeof(b), mask, zwp_mask_trim(mask, sizeof(mask))), "01 04 01 ab");
    SAME(zwp_get_nodes(b, sizeof(b)), "01 05");
    SAME(zwp_transfer_end(b, sizeof(b)), "01 0b 02");
    CHECK(zwp_parse((uint8_t[]){ 1, 6, 1, 0x2B }, 4, 3, &m) && m.cmd == ZWP_RANGE_INFO &&
          m.mask_len == 1, "RangeInfo");
    CHECK(!zwp_parse((uint8_t[]){ 1, 6, 5, 0x2B }, 4, 3, &m), "a RangeInfo shorter than its mask");

    static const char *suc[] = { "01 14 01 00 10", "01 14 01 11 02 08", "01 14 01 21 04 08",
                                 "01 14 01 31 06 08" };
    zwp_route_t r[ZWP_ROUTES];
    CHECK(zwnet_return_routes(3, (uint8_t[]){ 0x2B }, 1, r) == 4, "routes for RS 3");
    for (int i = 0; i < 4; i++) {
        SAME(zwp_assign_route(b, sizeof(b), ZWP_ASSIGN_SUC_ROUTE, i, &r[i]), suc[i]);
    }
    SAME(zwp_assign_route(b, sizeof(b), ZWP_ASSIGN_RETURN_ROUTE, 1, &r[1]), "01 0c 01 11 02 08");
    /* only node 1 in range: three empty slots */
    CHECK(zwnet_return_routes(9, (uint8_t[]){ 0x01 }, 1, r) == 1, "routes for RS 9");
    SAME(zwp_assign_route(b, sizeof(b), ZWP_ASSIGN_SUC_ROUTE, 2, &r[2]), "01 14 00 20 08");
    zw_route_clear();
    part("lost RS");
}

/* ---- the controller's rules --------------------------------------------- */

static void test_rules(void)
{
    const ctl_gains_t p_only = { 130, 0 }, pi = { 130, 960 * 60 };
    const int64_t MIN = 60 * 1000000LL;
    ctl_room_t room;
    ctl_state_t st = { 0 };
    int64_t t = MIN;
    ctl_room_defaults(&room, "Room A", 2, 3);

    /* the original CC's own answers and requests, byte for byte */
    room.setpoint = 2150;
    st.floor = 2240;
    st.floor_us = t;
    for (int i = 2; i <= 6; i += 2) {       /* a report, a full read, a button press */
        zw_frame_t q, a;
        dl_pdu_t req, rsp;
        zw_parse_frame(VEC_TALK[i].frame, VEC_TALK[i].len, &q);
        zw_parse_frame(VEC_TALK[i + 1].frame, VEC_TALK[i + 1].len, &a);
        dl_parse_pdu(VEC_KEY, q.payload, q.payload_len, &req);
        dl_parse_pdu(VEC_KEY, a.payload, a.payload_len, &rsp);
        bool changed = false;
        for (int k = 0; k < req.nwrite; k++) {
            changed |= ctl_accept_write(&room, &st, &req.writes[k], ctl_is_sentinel(&req), t) ==
                       CTL_W_CHANGED;
        }
        CHECK(changed == (i == 6), "request %d: changed %d", i, changed);
        dl_reg_t v[15];
        for (int k = 0; k < req.nread; k++) {
            v[k].id = req.reads[k];
            CHECK(ctl_serve(v[k].id, &room, &st, &v[k].value), "%04x isn't served", v[k].id);
        }
        uint8_t b[48];
        size_t n = dl_build_response(b, sizeof(b), VEC_KEY, rsp.proto, DL_SEQ_RSP | (req.seq & 7),
                                     0, v, req.nread);
        CHECK(n == a.payload_len && !memcmp(b, a.payload, n), "answer to request %d", i);
    }
    CHECK(room.setpoint == 2200 && st.air == 2137 && st.battery == 82, "what the RS wrote");
    zw_frame_t f;
    uint8_t b[48];
    zw_parse_frame(VEC_TALK[0].frame, VEC_TALK[0].len, &f);
    size_t n = ctl_build_request(b, sizeof(b), VEC_KEY, CTL_FT_STATUS, 0x10, 0);
    CHECK(n == f.payload_len && !memcmp(b, f.payload, n), "FT status request");
    zw_parse_frame(VEC_TALK[8].frame, VEC_TALK[8].len, &f);
    n = ctl_build_request(b, sizeof(b), VEC_KEY, CTL_RS_INIT, 0x12, 0);
    CHECK(n == f.payload_len && !memcmp(b, f.payload, n), "RS boot write");
    for (int k = 0; k < CTL_REQ_KINDS; k++) {
        dl_pdu_t q;
        n = ctl_build_request(b, sizeof(b), VEC_KEY, k, 0x13, 77);
        CHECK(n && dl_parse_pdu(VEC_KEY, b, n, &q) == DL_OK, "%s", ctl_req_name(k));
        for (int i = 0; i < q.nwrite; i++) {
            CHECK(q.writes[i].id != DL_REG_DEMAND || q.writes[i].value == 77, "its demand");
        }
    }

    /* what must not get through */
    dl_reg_t w = { DL_REG_ROOM_TEMP, 7755 };
    dl_pdu_t odd = { .nwrite = 1, .writes = { w } };
    CHECK(ctl_is_sentinel(&odd), "77.55 C isn't a sentinel");
    CHECK(ctl_accept_write(&room, &st, &w, true, t) == CTL_W_DISCARDED && st.air == 2137,
          "77.55 C taken");
    w = (dl_reg_t){ DL_REG_SETPOINT, 3000 };
    CHECK(ctl_accept_write(&room, &st, &w, true, t) == CTL_W_DISCARDED && room.setpoint == 2200,
          "a setpoint taken from a sentinel frame");
    room.max = 2500;
    CHECK(ctl_accept_write(&room, &st, &w, false, t) == CTL_W_CHANGED && room.setpoint == 2500,
          "the limit isn't kept");
    CHECK(ctl_clamp_setpoint(&room, 2124) == 2100 && ctl_clamp_setpoint(&room, 2126) == 2150,
          "the step");
    uint16_t v;
    CHECK(!ctl_serve(0x1234, &room, &st, &v), "an unknown register served");

    /* demand: the original's step responses */
    room.setpoint = 2200;
    room.max = 3500;
    st.air_us = t;
    st.air = 2100;
    CHECK(ctl_demand(&room, &st, &p_only, t) == 130, "1 C short: %u", st.demand);
    st.air = 1940;
    CHECK(ctl_demand(&room, &st, &p_only, t) == 255, "2.6 C short: %u", st.demand);
    st.air = 2200;
    CHECK(ctl_demand(&room, &st, &p_only, t) == 0, "at its setpoint: %u", st.demand);

    /* off: nothing, not even the floor minimum; the RS sees 7.00 C */
    room.floor_min = 2500;
    st.floor = 2400;
    CHECK(ctl_demand(&room, &st, &p_only, t) == 130, "floor 1 C under its minimum");
    room.on = false;
    st.air = 1500;
    CHECK(ctl_demand(&room, &st, &p_only, t) == 0, "heat off");
    CHECK(ctl_serve(DL_REG_SETPOINT, &room, &st, &v) && v == 700 &&
          ctl_serve(DL_REG_ROOM_OFF, &room, &st, &v) && v == DL_ROOM_OFF, "served when off");
    room.on = true;
    room.floor_min = 0;

    /* the integral: builds while short, holds in saturation, never leaves 0-255,
     * and carries the room alone when its RS goes silent */
    st = (ctl_state_t){ .air = 2150, .air_us = t };
    for (int i = 0; i < 16 * 15; i++) {         /* 16 h, a turn every 4 minutes */
        st.air_us = t += 4 * MIN;
        ctl_demand(&room, &st, &pi, t);
    }
    CHECK(st.air_i > 60 && st.air_i < 70, "the integral after Ti at 0.5 C short: %.1f", st.air_i);
    float held = st.air_i;
    st.air = 1900;
    ctl_demand(&room, &st, &pi, t += 4 * MIN);
    CHECK(st.demand == 255 && st.air_i == held, "wound up in saturation");
    int64_t silent = t + CTL_AIR_MAX_S * 1000000LL + MIN;
    for (int i = 0; i < 100; i++) {
        ctl_demand(&room, &st, &pi, silent += 4 * MIN);
    }
    CHECK(st.air_i == held && st.demand == (uint8_t)(held + 0.5f), "RS silent: demand %u",
          st.demand);
    part("controller rules");
}

/* ---- the sniffer's rules, one by one ------------------------------------ */

#define SECOND  1000000

typedef struct {
    sniff_t *s;
    int64_t  t;
    uint8_t  zseq, seq[256];
    uint32_t home;
} feed_t;

static uint32_t feed(feed_t *x, uint8_t src, uint8_t dst, const uint8_t *pl, size_t n)
{
    uint8_t b[64];
    x->t += 20000;
    x->zseq = x->zseq % 15 + 1;
    n = zw_build_singlecast(b, sizeof(b), x->home, src, dst, x->zseq, ZW_FC1_ACK_REQ, pl, n);
    return sniff_frame(x->s, b, n, -60, x->t);
}

/* The CC asks an FT; `temp` 0: the answer isn't heard. */
static uint32_t feed_ft(feed_t *x, uint8_t ft, ctl_req_t kind, uint16_t temp)
{
    uint8_t pl[64], seq = x->seq[ft] = 0x10 | ((x->seq[ft] + 1) & 7);
    uint32_t ev = feed(x, 1, ft, pl, ctl_build_request(pl, sizeof(pl), VEC_KEY, kind, seq, 0));
    dl_reg_t v = { DL_REG_FLOOR_TEMP, temp };
    if (kind == CTL_FT_POLL && temp) {
        ev |= feed(x, ft, 1, pl, dl_build_response(pl, sizeof(pl), VEC_KEY, DL_PROTO_REG,
                                                   0x08 | (seq & 7), 0, &v, 1));
    }
    return ev;
}

/* An RS calls and is served floor temperature `temp`; `set` is a button press. */
static uint32_t feed_rs(feed_t *x, uint8_t rs, uint16_t temp, uint16_t set)
{
    static const uint16_t rd[] = { DL_REG_FLOOR_TEMP };
    uint8_t pl[64], seq = x->seq[rs] = 0x10 | ((x->seq[rs] + 1) & 7);
    dl_reg_t w[] = { { DL_REG_ROOM_TEMP, 2100 }, { DL_REG_SETPOINT, set } };
    uint32_t ev = feed(x, rs, 1, pl, dl_build_request(pl, sizeof(pl), VEC_KEY, seq, rs - 1, w,
                                                      set ? 2 : 1, rd, 1));
    dl_reg_t v = { DL_REG_FLOOR_TEMP, temp };
    return ev | feed(x, 1, rs, pl, dl_build_response(pl, sizeof(pl), VEC_KEY, DL_PROTO_REG,
                                                     0x08 | (seq & 7), 0, &v, 1));
}

/* A network whose home ID, FTs 2 and 4, and RSs 3 and 5 are known. */
static feed_t known_network(sniff_t *s)
{
    feed_t x = { .s = s, .t = SECOND, .home = VEC_HOME };
    sniff_init(s);
    sniff_restore(s, VEC_HOME, false, VEC_KEY);
    for (uint8_t i = 2; i <= 5; i++) {
        sniff_restore_node(s, i, i % 2 ? SNIFF_RS : SNIFF_FT, i % 2 ? i - 1 : 0);
    }
    return x;
}

static int partner(const sniff_t *s, uint8_t rs)
{
    const sniff_node_t *n = sniff_find(s, rs);
    return n ? n->partner : -1;
}

static void test_sniffer_rules(void)
{
    static sniff_t s;
    uint8_t pl[64];

    /* the home ID: five frames, two of them DEVIlink's */
    feed_t x = { .s = &s, .t = SECOND, .home = VEC_HOME };
    sniff_init(&s);
    for (int i = 0; i < 4; i++) {
        feed_ft(&x, 2, CTL_FT_STATUS, 0);
    }
    CHECK(!s.home, "a home ID after four frames");
    CHECK((feed_ft(&x, 2, CTL_FT_STATUS, 0) & SNIFF_EV_HOME) && s.home == VEC_HOME,
          "no home ID after five");
    x.home = VEC_HOME ^ 0x08;           /* a damaged copy, over and over */
    for (int i = 0; i < 20; i++) {
        feed_ft(&x, 2, CTL_FT_STATUS, 0);
    }
    CHECK(!s.other_home, "a damaged home ID taken for a second network");
    x.home = OTHER_HOME;
    for (int i = 0; i < 5; i++) {
        feed_ft(&x, 2, CTL_FT_STATUS, 0);
    }
    CHECK(s.other_home == OTHER_HOME, "a second network missed");

    /* a device: three frames close together, not spread over a day */
    x = known_network(&s);
    for (int i = 0; i < 12; i++) {
        feed_ft(&x, 6, CTL_FT_PUSH, 0);
        x.t += 2 * 3600 * (int64_t)SECOND;
    }
    CHECK(sniff_find(&s, 6)->kind == SNIFF_UNKNOWN, "an FT from stray frames hours apart");
    for (int i = 0; i < 3; i++) {
        CHECK(sniff_find(&s, 6)->kind == SNIFF_UNKNOWN, "an FT after %d frames", i);
        feed_ft(&x, 6, CTL_FT_PUSH, 0);
        x.t += 240 * SECOND;
    }
    CHECK(sniff_find(&s, 6)->kind == SNIFF_FT, "no FT after three frames in a row");

    /* floors: five agreements, not four */
    x = known_network(&s);
    for (int i = 0; i < 5; i++) {
        CHECK(partner(&s, 3) == 0, "paired after %d agreements", i);
        feed_ft(&x, 2, CTL_FT_POLL, 2200 + i);
        feed_ft(&x, 4, CTL_FT_POLL, 2300 + i);
        feed_rs(&x, 3, 2200 + i, 0);
        x.t += 240 * SECOND;
    }
    CHECK(partner(&s, 3) == 2 && sniff_find(&s, 3)->how == SNIFF_PAIR_FLOOR, "RS 3 not paired");

    /* the CC got a report that wasn't heard: that is not a disagreement */
    x = known_network(&s);
    for (int i = 0; i < 10; i++) {
        bool heard = i % 2 == 0;
        feed_ft(&x, 2, CTL_FT_POLL, heard ? 2200 + i : 0);
        feed_rs(&x, 3, 2200 + i, 0);
        x.t += 120 * SECOND;
    }
    CHECK(partner(&s, 3) == 2, "missed reports counted against the pair");

    /* the wrong FT, right half of the time, with the right one never heard */
    x = known_network(&s);
    for (int i = 0; i < 40; i++) {
        feed_ft(&x, 2, CTL_FT_POLL, 2200 + i);
        feed_rs(&x, 3, 2200 + i + i / 2 % 2, 0);
        x.t += 240 * SECOND;
        CHECK(partner(&s, 3) == 0 || i < 5, "paired with an FT that agrees half of the time");
    }

    /* always the same value: no evidence, however often */
    x = known_network(&s);
    for (int i = 0; i < 20; i++) {
        feed_ft(&x, 2, CTL_FT_POLL, 2201);
        feed_ft(&x, 2, CTL_FT_POLL, 2200);
        feed_rs(&x, 3, 2200, 0);
        x.t += 240 * SECOND;
    }
    CHECK(partner(&s, 3) == 0, "paired on a single value");

    /* two floors in step: not until they part */
    x = known_network(&s);
    for (int i = 0; i < 40; i++) {
        feed_ft(&x, 2, CTL_FT_POLL, 2200 + i);
        feed_ft(&x, 4, CTL_FT_POLL, i < 10 ? 2200 + i : 2300);
        feed_rs(&x, 3, 2200 + i, 0);
        x.t += 240 * SECOND;
        CHECK(i >= 10 || partner(&s, 3) == 0, "paired while two floors agree");
    }
    CHECK(partner(&s, 3) == 2, "not paired after the floors parted");

    /* a press: the FT pushed to within seconds, twice */
    static const struct { const char *what; int delay_ms, ft2, rs2; bool heard2; int want; } c[] = {
        { "one push", 2000, 0, 0, false, 2 },
        { "a push too soon", 100, 0, 0, false, 0 },
        { "a push too late", 7000, 0, 0, false, 0 },
        { "pushes to two FTs", 2000, 4, 0, false, 0 },
        { "a press in another room too", 2000, 0, 5, true, 0 },
        { "the same, its request missed", 2000, 0, 5, false, 0 },
    };
    for (int k = 0; k < COUNT(c); k++) {
        x = known_network(&s);
        for (int i = 0; i < 2; i++) {
            CHECK(partner(&s, 3) == 0, "%s: paired after %d", c[k].what, i);
            feed_rs(&x, 3, 0, (uint16_t)(2000 + 50 * i));
            if (c[k].rs2 && c[k].heard2) {
                feed_rs(&x, (uint8_t)c[k].rs2, 0, 2000);
            } else if (c[k].rs2) {
                feed(&x, 1, (uint8_t)c[k].rs2, pl,
                     dl_build_response(pl, sizeof(pl), VEC_KEY, DL_PROTO_REG, 0x08, 0, NULL, 0));
            }
            x.t += c[k].delay_ms * 1000;
            feed_ft(&x, 2, CTL_FT_PUSH, 0);
            if (c[k].ft2) {
                feed_ft(&x, (uint8_t)c[k].ft2, CTL_FT_PUSH, 0);
            }
            sniff_tick(&s, x.t += 10 * SECOND);
        }
        CHECK(partner(&s, 3) == c[k].want && partner(&s, 5) == 0, "%s: RS 3 with FT %d",
              c[k].what, partner(&s, 3));
    }
    part("sniffer: rule by rule");
}

/* ---- the sniffer against a simulated network ---------------------------- */

/*
 * The example network over a day: CC 1, and rooms A-D with FT 2/RS 3,
 * FT 4/RS 5 (included again as RS 12 during the day), FT 6/RS 7 and FT 8/RS 9,
 * the last room behind a repeater. The floors start within half a degree of
 * each other and wander, so they often agree by chance. The sniffer misses
 * frames, gets others damaged, and also hears a neighbour's ordinary Z-Wave
 * network and noise.
 */
#define ROOMS   4

typedef struct {
    /* the scenario */
    int     loss, corrupt;      /* percent of frames */
    bool    key_heard;          /* the key frame arrives good */
    bool    key_damaged;        /* it arrives with one wrong bit */
    bool    presses;            /* setpoints are changed at the RSs */
    bool    second_devilink;    /* the neighbour has a DEVIlink network too */
    bool    alike;              /* the floors share a few values, one FT is never heard,
                                   and people press buttons in two rooms at once */
    /* the network */
    uint8_t ft[ROOMS], rs[ROOMS], flag[ROOMS];
    int     floor[ROOMS];
    int     known[ROOMS];       /* the floor temperature the CC has */
    int     setpoint[ROOMS];
    int64_t call_at[ROOMS];
    uint8_t cc_seq[ZW_NODE_MAX + 1], rs_seq[ZW_NODE_MAX + 1], zseq;
    /* the sniffer */
    sniff_t *s;
    int64_t t;
    uint32_t ev;
    int64_t home_t, key_t, pairs_t;
} sim_t;

/* Nothing it reports may ever be wrong, whatever it has heard so far. */
static void never_wrong(sim_t *m)
{
    const sniff_t *s = m->s;
    if (!m->second_devilink) {
        CHECK(!s->home || s->home == VEC_HOME, "home ID %08x", (unsigned)s->home);
        CHECK(!s->other_home, "conflict with %08x", (unsigned)s->other_home);
    }
    CHECK(!s->key_ok || !memcmp(s->key, VEC_KEY, 16), "a wrong key");
    for (int i = 0; i < SNIFF_NODES; i++) {
        const sniff_node_t *n = &s->nodes[i];
        if (!n->id || n->kind == SNIFF_UNKNOWN) {
            continue;
        }
        int room = -1;
        bool rs = false;
        for (int r = 0; r < ROOMS; r++) {
            if (n->id == m->ft[r]) room = r;
            if (n->id == m->rs[r] || (r == 1 && (n->id == 5 || n->id == 12))) room = r, rs = true;
        }
        CHECK(room >= 0 && rs == (n->kind == SNIFF_RS), "node %d as %s", n->id,
              n->kind == SNIFF_RS ? "RS" : "FT");
        if (room >= 0 && n->partner) {
            CHECK(n->partner == m->ft[room], "RS %d paired with FT %d", n->id, n->partner);
        }
        CHECK(!n->replaced_by || (n->id == 5 && n->replaced_by == 12), "node %d replaced by %d",
              n->id, n->replaced_by);
        if (room >= 0 && rs && n->setpoint) {
            CHECK(n->setpoint >= 1500 && n->setpoint <= 2500 && n->setpoint % 50 == 0,
                  "setpoint %d", n->setpoint);
        }
    }
}

/* One frame on the air: missed, damaged, or as it is. */
static void hear(sim_t *m, const uint8_t *frame, size_t len, bool sure)
{
    uint8_t b[64];
    m->t += 12000 + rnd(3000);
    if (!sure && chance(m->loss)) {
        return;
    }
    memcpy(b, frame, len);
    if (!sure && chance(m->corrupt)) {
        for (int k = 1 + rnd(4); k; k--) {
            int bit = rnd((uint32_t)len * 8);
            b[bit / 8] ^= 0x80 >> (bit % 8);
        }
    }
    uint32_t ev = sniff_frame(m->s, b, len, -60 - (int)rnd(30), m->t);
    m->ev |= ev;
    if (ev) {
        never_wrong(m);
    }
}

/* A payload from `src` to `dst` with the MAC ACK; room D goes through FT 4. */
static void say(sim_t *m, uint8_t src, uint8_t dst, const uint8_t *pl, size_t n)
{
    uint8_t b[64], far = src == 1 ? dst : src, via = 4;
    if (m->alike && src == 6) {
        m->t += 30000;
        return;
    }
    int copies = chance(90) ? 1 : 2;                /* a retry now and then */
    m->zseq = m->zseq % 15 + 1;
    for (int c = 0; c < copies; c++) {
        if (far == 8 || far == 9) {
            for (int hop = 0; hop < 2; hop++) {
                size_t k = zw_build_routed(b, sizeof(b), VEC_HOME, src, dst, m->zseq,
                                           ZW_FC1_ACK_REQ, 0, 1, (uint8_t)hop, &via, pl, n);
                hear(m, b, k, false);
            }
        } else {
            hear(m, b, zw_build_singlecast(b, sizeof(b), VEC_HOME, src, dst, m->zseq,
                                           ZW_FC1_ACK_REQ, pl, n), false);
            hear(m, b, zw_build_ack(b, sizeof(b), VEC_HOME, dst, src, m->zseq), false);
        }
    }
}

static void cc_asks(sim_t *m, int r, ctl_req_t kind, uint8_t demand)
{
    uint8_t pl[64], ft = m->ft[r];
    uint8_t seq = m->cc_seq[ft] = 0x10 | ((m->cc_seq[ft] + 1) & 7);
    dl_pdu_t q;
    dl_reg_t v[15];
    size_t n = ctl_build_request(pl, sizeof(pl), VEC_KEY, kind, seq, demand);
    dl_parse_pdu(VEC_KEY, pl, n, &q);
    say(m, 1, ft, pl, n);
    for (int i = 0; i < q.nread; i++) {
        v[i].id = q.reads[i];
        v[i].value = q.reads[i] == DL_REG_FLOOR_TEMP ? (uint16_t)m->floor[r] : 0;
        if (q.reads[i] == DL_REG_FLOOR_TEMP) {
            m->known[r] = m->floor[r];
        }
    }
    m->t += 200000;
    n = dl_build_response(pl, sizeof(pl), VEC_KEY, DL_PROTO_REG, 0x08 | (seq & 7), 0, v, q.nread);
    say(m, ft, 1, pl, n);
}

static void rs_calls(sim_t *m, int r, bool press)
{
    static const uint16_t rd[] = { 0x7001, 0x7003, 0x03F0, 0x7100, 0x0323, 0x0326, 0x0327,
                                   0x0304, 0x0301, 0x0302, 0x0303, 0x0305, 0x0306, 0x0307,
                                   0x0325 };
    static const uint16_t full[] = { 0x7001, 0x7003, 0x03F0, 0x7100, 0x0323, 0x0326, 0x0327,
                                     0x0301, 0x0302, 0x0303, 0x0304, 0x0305, 0x0306, 0x0307,
                                     0x0325 };
    uint8_t pl[64], rs = m->rs[r];
    dl_reg_t w[3], v[15];
    int nw = 0;
    if (press) {
        m->setpoint[r] = 1500 + 50 * (int)rnd(21);
        w[nw++] = (dl_reg_t){ DL_REG_SETPOINT, (uint16_t)m->setpoint[r] };
    }
    w[nw++] = (dl_reg_t){ DL_REG_ROOM_TEMP, (uint16_t)(2000 + rnd(200)) };
    w[nw++] = (dl_reg_t){ DL_REG_BATTERY, 82 };
    for (int block = 0; block < (press ? 2 : 1); block++) {
        const uint16_t *ids = block ? full : rd;
        int nr = block ? 15 : 8;
        uint8_t seq = m->rs_seq[rs] = 0x10 | ((m->rs_seq[rs] + 1) & 7);
        size_t n = dl_build_request(pl, sizeof(pl), VEC_KEY, seq, m->flag[r], w, block ? 0 : nw,
                                    ids, nr);
        say(m, rs, 1, pl, n);
        ctl_room_t room;
        ctl_state_t st = { .floor = (int16_t)m->known[r], .floor_us = 1 };
        ctl_room_defaults(&room, "", 0, 0);
        room.setpoint = (int16_t)m->setpoint[r];
        for (int i = 0; i < nr; i++) {
            v[i].id = ids[i];
            ctl_serve(ids[i], &room, &st, &v[i].value);
        }
        m->t += 80000;
        n = dl_build_response(pl, sizeof(pl), VEC_KEY, DL_PROTO_REG, 0x08 | (seq & 7), 0, v, nr);
        say(m, 1, rs, pl, n);
        m->t += 400000;
    }
    if (press) {
        m->t += rnd(3000000);
        cc_asks(m, r, CTL_FT_PUSH, (uint8_t)rnd(256));
    }
}

/* RS 5 is removed and added again: the CC gives it number 12 and the key. */
static void include_again(sim_t *m)
{
    uint8_t pl[64] = { 0x91, 0x00, 0x02, 0x80, 0x04 }, b[64];
    memcpy(pl + 5, VEC_KEY, 16);
    size_t n = zw_build_singlecast(b, sizeof(b), VEC_HOME, 1, 12, 3, ZW_FC1_ACK_REQ, pl, 21);
    CHECK(n == 31, "the key frame is %u bytes", (unsigned)n);
    if (m->key_damaged) {
        int bit = 14 * 8 + rnd(16 * 8);             /* somewhere in the key */
        b[bit / 8] ^= 0x80 >> (bit % 8);
    }
    if (m->key_heard || m->key_damaged) {
        hear(m, b, n, true);
    }
    m->rs[1] = 12;
    m->call_at[1] = m->t + 5000000;
}

static void neighbour(sim_t *m)
{
    uint8_t b[64], pl[20] = { 0x31, 0x05 };
    if (m->second_devilink && chance(50)) {
        memcpy(pl, (uint8_t[]){ 0x91, 0x00, 0x02, 0x10 }, 4);
    }
    uint8_t a = (uint8_t)(1 + rnd(20)), d = chance(70) ? 1 : (uint8_t)(1 + rnd(20));
    hear(m, b, zw_build_singlecast(b, sizeof(b), OTHER_HOME, a, d, (uint8_t)(1 + rnd(15)),
                                   ZW_FC1_ACK_REQ, pl, 4 + rnd(16)), false);
}

static void noise(sim_t *m)
{
    uint8_t b[64];
    size_t n = 10 + rnd(55);
    for (size_t i = 0; i < n; i++) {
        b[i] = (uint8_t)rnd(256);
    }
    b[7] = (uint8_t)n;              /* the radio already checks the length */
    if (chance(20)) {
        b[n - 1] = zw_checksum(b, n - 1);
    }
    hear(m, b, n, true);
}

static void run_day(sim_t *m, uint64_t seed, int hours)
{
    const int64_t S = 1000000;
    s_rng = seed * 0x9E3779B97F4A7C15ull + 1;
    int boot_h = 1 + rnd(hours), again_h = hours / 3;
    bool again = false, booted = false;
    sniff_init(m->s);
    m->t = 1000;
    for (int r = 0; r < ROOMS; r++) {
        m->ft[r] = (uint8_t)(2 + 2 * r);
        m->rs[r] = (uint8_t)(3 + 2 * r);
        m->flag[r] = (uint8_t)(2 + 2 * r);
        m->floor[r] = 2200 + (int)rnd(50);
        m->known[r] = 0;
        m->setpoint[r] = 1500 + 50 * (int)rnd(21);
        m->call_at[r] = (int64_t)rnd(1800) * S;
    }
    for (int64_t sec = 0; sec < hours * 3600; sec++) {
        if (m->t < sec * S) {
            m->t = sec * S;
        }
        for (int r = 0; r < ROOMS; r++) {
            if (m->alike) {
                if (sec % 600 == 0) m->floor[r] = 2200 + 5 * (int)rnd(8);
            } else if (sec % 60 == 0 && chance(50)) {
                m->floor[r] += (int)rnd(7) - 3;
            }
            if (sec % 240 == 60 * r) {
                cc_asks(m, r, CTL_FT_POLL, (uint8_t)rnd(256));
                cc_asks(m, r, CTL_FT_STATUS, 0);
            }
            if (m->known[r] && m->t >= m->call_at[r]) {
                int also = rnd(ROOMS);
                bool press = m->presses && chance(15);
                rs_calls(m, r, press);
                if (press && m->alike && also != r) {
                    rs_calls(m, also, true);
                }
                m->call_at[r] = m->t + (90 + rnd(chance(50) ? 60 : 2300)) * S;
            }
        }
        if (!again && sec >= again_h * 3600) {
            again = true;
            include_again(m);
        }
        if (!booted && sec >= boot_h * 3600) {          /* the CC restarts */
            booted = true;
            for (int r = 0; r < ROOMS; r++) {
                cc_asks(m, r, CTL_FT_PUSH, 0);
                cc_asks(m, r, CTL_FT_BOOT_STATUS, 0);
            }
        }
        if (chance(3)) neighbour(m);
        if (chance(1)) noise(m);
        m->ev |= sniff_tick(m->s, m->t);
        if (!m->home_t && m->s->home) m->home_t = m->t;
        if (!m->key_t && m->s->key_ok) m->key_t = m->t;
        if (!m->pairs_t) {
            int pairs = 0;
            for (int r = 0; r < ROOMS; r++) {
                const sniff_node_t *n = sniff_find(m->s, m->rs[r]);
                pairs += n && n->partner == m->ft[r];
            }
            m->pairs_t = pairs == ROOMS ? m->t : 0;
        }
    }
    never_wrong(m);
}

static int cmp64(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

static void test_sniffer(int days, int first)
{
    static sniff_t s;
    static int64_t pairs[5][1000];
    static const struct { const char *name; sim_t m; } sc[] = {
        { "sniffer: key heard", { .loss = 10, .corrupt = 5, .key_heard = true, .presses = true } },
        { "sniffer: key damaged", { .loss = 10, .corrupt = 5, .key_damaged = true } },
        { "sniffer: no key", { .loss = 20, .corrupt = 10 } },
        { "sniffer: poor reception", { .loss = 40, .corrupt = 20, .key_heard = true,
                                       .presses = true } },
        { "sniffer: floors alike", { .loss = 10, .corrupt = 5, .presses = true, .alike = true } },
    };
    days = days > 1000 ? 1000 : days;
    for (int c = 0; c < COUNT(sc); c++) {
        int paired = 0, replaced = 0;
        for (int d = 0; d < days; d++) {
            sim_t m = sc[c].m;
            m.s = &s;
            run_day(&m, (uint64_t)c * 1000000 + d + first, 24);
            CHECK(s.home == VEC_HOME && m.home_t < 30 * 60 * 1000000LL, "day %d: home ID", d + first);
            bool key = m.key_heard || m.key_damaged;
            CHECK(s.key_ok == key, "day %d: key %d", d + first, s.key_ok);
            for (int r = 0; r < ROOMS; r++) {
                const sniff_node_t *f = sniff_find(&s, m.ft[r]), *q = sniff_find(&s, m.rs[r]);
                CHECK(f && f->kind == SNIFF_FT && q && q->kind == SNIFF_RS, "day %d room %d",
                      d + first, r);
                if (q && key && m.presses && q->setpoint) {
                    /* the setpoint can come from the RS, the rest only from the CC */
                    CHECK(q->on != 0 && (!q->min || q->min == 700) &&
                          (!q->max || q->max == 3500), "day %d: settings", d + first);
                }
            }
            const sniff_node_t *old = sniff_find(&s, 5);
            replaced += old && old->replaced_by == 12;
            pairs[c][d] = m.pairs_t ? m.pairs_t : INT64_MAX;
            paired += m.pairs_t != 0;
        }
        qsort(pairs[c], days, sizeof(pairs[c][0]), cmp64);
        CHECK(paired >= days * (c == 3 ? 80 : c == 4 ? 0 : 95) / 100,
              "all rooms paired on %d of %d days", paired, days);
        CHECK(replaced >= days * 95 / 100, "5 -> 12 seen on %d of %d days", replaced, days);
        part(sc[c].name);
        if (paired > days / 2) {
            printf("     %d of %d days: all rooms paired within the day, half of them in %.1f h\n",
                   paired, days, pairs[c][days / 2] / 3.6e9);
        }
    }

    /* a second DEVIlink network in range: the user has to choose */
    sim_t m = { .loss = 10, .corrupt = 5, .second_devilink = true, .s = &s };
    run_day(&m, 99, 3);
    CHECK(s.home && s.other_home && s.home != s.other_home && (m.ev & SNIFF_EV_CONFLICT),
          "two networks: %08x and %08x", (unsigned)s.home, (unsigned)s.other_home);
    sniff_set_home(&s, VEC_HOME);
    CHECK(s.home == VEC_HOME && s.home_manual && !s.other_home, "home by hand");

    /* a key by hand: believed only when MACs agree */
    uint8_t wrong[16] = { 1, 2, 3 };
    m = (sim_t){ .loss = 10, .corrupt = 5, .s = &s };
    run_day(&m, 100, 1);
    CHECK(!(sniff_set_key(&s, wrong) & SNIFF_EV_KEY) && sniff_key_state(&s) == SNIFF_KEY_CHECKING,
          "a wrong key by hand was believed");
    CHECK((sniff_set_key(&s, VEC_KEY) & SNIFF_EV_KEY) && sniff_key_state(&s) == SNIFF_KEY_PROVEN,
          "the right key by hand, with frames already heard");
    part("sniffer: by hand");
}

int main(int argc, char **argv)
{
    test_mac();
    test_frames();
    test_repair();
    test_chips();
    test_routes();
    test_lost_rs();
    test_rules();
    test_sniffer_rules();
    test_sniffer(argc > 1 ? atoi(argv[1]) : 100, argc > 2 ? atoi(argv[2]) : 1);
    printf(s_failed ? "%d of %d checks FAILED\n" : "all passed\n", s_failed, s_checks);
    return s_failed != 0;
}
