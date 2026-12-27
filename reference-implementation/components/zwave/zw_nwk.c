/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * Node 1's network layer: routed singlecasts as source and destination.
 * G.9959 leaves routing out of scope; the rules here are zwave-js's and what
 * was confirmed on air (devilink-protocol-specification.md, section 2.5). A
 * request from node 1 to node 6 through node 2:
 *
 *   +0 ms   data  1->6 via 2  hop 0  fc 0x81   1 => 2
 *   +17 ms  data  1->6 via 2  hop 1  fc 0x81   2 => 6
 *   +25 ms  rACK  6->1 via 2  hop 0  fc 0x81   6 => 2
 *   +31 ms  rACK  6->1 via 2  hop F  fc 0xC1   2 => 1   (ACK Req)
 *   +38 ms  ACK   1->2  same seq               the MAC ACK for that leg
 *
 * So routed data carries no ACK Req on any leg and is confirmed end to end by
 * a routed ACK: same seq, same route list, src = the data's destination. The
 * routed ACK's leg into the original source does request a MAC ACK. A repeater
 * that cannot reach the next hop sends a routed error instead.
 *
 * When every route the table has for an FT fails, the send goes on with routes
 * from zw_route_search_paths(), a few per send so one dead FT can't hold up
 * the controller's cycle. The first that works lands in the table like any
 * other. A full pass without one rests that node's search, longer each time.
 *
 * Node 1 is never a repeater: no route seen on air has ever named it.
 */
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "zw_internal.h"

static const char *TAG = "zw_nwk";

/* Routed ACK wait: 25..32 ms for one repeater; each further hop is one more
 * data and one more ACK leg, ~7 ms each, with margin. */
#define RACK_WAIT_MS(n)     (40 + 30 * (n))
/* After our routed ACK the repeaters carry it on, and its destination
 * MAC-ACKs the last of them: nothing of ours may go on air until that is done.
 * The CCA can't guard it, because the first relay starts ~3 ms after our ACK
 * ends and the later ones may be too weak to hear. */
#define ROUTED_ACK_QUIET_MS 35
/* Routed data is retransmitted like a MAC frame, then the next route is tried. */
#define ROUTED_SENDS        3
/* Routes a send may add once the table's have failed. */
#define SEARCH_PER_SEND     4
/* After a full pass without a route: 4 min (an FT's cycle), doubling to 1 h. */
#define SEARCH_REST_S       (4 * 60)
#define SEARCH_REST_MAX_S   (60 * 60)

typedef struct {
    uint8_t           dst;
    uint8_t           payload[ZW_PAYLOAD_MAX];
    size_t            len;
    zw_result_t      *res;
    SemaphoreHandle_t done;
} req_t;

static QueueHandle_t s_q;
static zw_rx_cb_t    s_rx_cb;

/* Per node, where its search is. */
typedef struct {
    uint8_t  cursor;        /* the next entry of the generated list to try */
    uint8_t  total;         /* the list's length at the last search */
    uint8_t  passes;        /* full passes without a route */
    bool     full;          /* zw_search_next(): the whole list, now */
    uint32_t rest_until_s;  /* uptime second */
} search_t;

static bool      s_active;
static req_t     s_req;
static zw_path_t s_paths[ZW_PATHS_PER_NODE + ZW_SEARCH_MAX];
static int       s_npaths;
static int       s_attempt;
static bool      s_tried_routed;
static bool      s_searched;            /* this send has added search routes */
static search_t  s_search[ZW_NODE_MAX + 1];
/* Requests from other tasks, applied by the link-layer task between sends. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t   s_forget_req[ZW_MASK_BYTES];
static bool      s_forget_all;
static uint8_t   s_full_req[ZW_MASK_BYTES];
static volatile bool s_requests;        /* set with them, a cheap check per poll */
typedef struct {
    uint8_t node;
    uint8_t len;
    uint8_t mask[ZW_MASK_BYTES];
} neighbours_t;
static QueueHandle_t s_nq;              /* zw_add_neighbours() */
static enum { N_MAC, N_WAIT_RACK, N_BACKOFF } s_state;
static zw_mac_job_t s_job;
static int       s_rsends;
static int       s_sends;
static int64_t   s_deadline;
static int64_t   s_start;

esp_err_t zw_nwk_init(zw_rx_cb_t on_rx)
{
    s_rx_cb = on_rx;
    s_q = xQueueCreate(2, sizeof(req_t));
    s_nq = xQueueCreate(4, sizeof(neighbours_t));
    return s_q && s_nq ? ESP_OK : ESP_ERR_NO_MEM;
}

static const zw_path_t *path(void)
{
    return &s_paths[s_attempt];
}

static void describe(const zw_path_t *p, char *buf, size_t cap)
{
    int k = snprintf(buf, cap, p->nrep ? "via" : "direct");
    for (int i = 0; i < p->nrep && k < (int)cap; i++) {
        k += snprintf(buf + k, cap - k, i ? ",%u" : " %u", p->rep[i]);
    }
}

static bool bit(const uint8_t *m, int n)
{
    return m[n >> 3] & (1u << (n & 7));
}

static uint32_t uptime_s(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000000);
}

static bool same_path(const zw_path_t *a, const zw_path_t *b)
{
    return a->nrep == b->nrep && memcmp(a->rep, b->rep, a->nrep) == 0;
}

/* The table's routes have all failed: adds the next few the search gives,
 * false if there are none to add (or this node isn't searched). */
static bool search_more(void)
{
    static zw_path_t gen[ZW_SEARCH_MAX];    /* too big for the task's stack */
    search_t *s = &s_search[s_req.dst];
    if (s_searched || !zw_is_repeater(s_req.dst) ||
        (!s->full && uptime_s() < s->rest_until_s)) {
        return false;
    }
    int n = zw_route_search_paths(s_req.dst, gen, ZW_SEARCH_MAX);
    s_searched = true;
    s->total = (uint8_t)n;
    if (s->cursor >= n) {
        s->cursor = 0;      /* the graph changed under it: from the top */
    }
    int budget = s->full ? n : SEARCH_PER_SEND, added = 0;
    s->full = false;
    while (s->cursor < n && added < budget) {
        const zw_path_t *p = &gen[s->cursor++];
        bool dup = false;
        for (int i = 0; i < s_npaths && !dup; i++) {
            dup = same_path(&s_paths[i], p);    /* the "try direct" of an empty table */
        }
        if (!dup) {
            s_paths[s_npaths++] = *p;
            added++;
        }
    }
    ESP_LOGI(TAG, "to %u: known routes failed, searching (%d of %d tried so far)", s_req.dst,
             s->cursor, n);
    return added > 0;
}

/* Where the node's search goes next: back to the start on a route; a rest when
 * the whole list has been tried. */
static void search_done(zw_status_t st)
{
    search_t *s = &s_search[s_req.dst];
    if (st == ZW_OK) {
        memset(s, 0, sizeof(*s));
        return;
    }
    if (s_searched && s->cursor >= s->total) {
        uint32_t rest = SEARCH_REST_S;
        for (int i = 0; i < s->passes && rest < SEARCH_REST_MAX_S; i++) {
            rest *= 2;
        }
        rest = rest < SEARCH_REST_MAX_S ? rest : SEARCH_REST_MAX_S;
        s->cursor = 0;
        s->rest_until_s = uptime_s() + rest;
        s->passes += s->passes < 8;
        ESP_LOGW(TAG, "to %u: every route searched, none worked; again in %lu min", s_req.dst,
                 (unsigned long)rest / 60);
    }
}

static void finish(zw_status_t st)
{
    zw_result_t r = {
        .status = st,
        .attempts = s_attempt + (s_attempt < s_npaths),
        .sends = s_sends,
        .ms = (int)((esp_timer_get_time() - s_start) / 1000),
    };
    search_done(st);
    zw_mac_count_send(st, s_sends);
    zw_path_t last = { 0 };
    if (s_npaths) {
        last = s_paths[s_attempt < s_npaths ? s_attempt : s_npaths - 1];
        r.nrep = last.nrep;
        memcpy(r.route, last.rep, last.nrep);
    }
    char via[24];
    describe(&last, via, sizeof(via));
    ESP_LOGD(TAG, "to %u: %s (%s, %d route(s), %d send(s), %d ms)", s_req.dst,
             zw_status_name(st), via, r.attempts, r.sends, r.ms);
    *s_req.res = r;
    s_active = false;
    xSemaphoreGive(s_req.done);         /* the caller's buffers are gone after this */
}

/* The next route that the payload fits, or the end of the send. */
static void start_attempt(void)
{
    while (1) {
        if (s_attempt >= s_npaths && !search_more()) {
            s_attempt = s_npaths;
            finish(s_tried_routed ? ZW_ROUTE_FAILED : ZW_NO_ACK);
            return;
        }
        const zw_path_t *p = path();
        memset(&s_job, 0, sizeof(s_job));
        s_job.seq = zw_mac_next_seq();
        if (p->nrep == 0) {
            /* direct: a singlecast with ACK Req, the MAC retries it */
            s_job.len = zw_build_singlecast(s_job.frame, sizeof(s_job.frame), zw_home,
                                            ZW_OWN_NODE, s_req.dst, s_job.seq, ZW_FC1_ACK_REQ,
                                            s_req.payload, s_req.len);
            s_job.want_ack = true;
            s_job.ack_from = s_req.dst;
        } else {
            /* routed data: no ACK Req, hop 0, confirmed by the routed ACK */
            s_job.len = zw_build_routed(s_job.frame, sizeof(s_job.frame), zw_home, ZW_OWN_NODE,
                                        s_req.dst, s_job.seq, 0, 0, p->nrep, 0, p->rep,
                                        s_req.payload, s_req.len);
            s_tried_routed = true;
        }
        if (s_job.len) {
            break;
        }
        s_attempt++;                    /* too long for this route */
    }
    s_rsends = 1;
    zw_mac_submit(&s_job);
    s_state = N_MAC;
}

static void next_attempt(void)
{
    s_attempt++;
    start_attempt();
}

/* The other tasks' requests, between sends. */
static void apply_requests(void)
{
    uint8_t forget[ZW_MASK_BYTES], full[ZW_MASK_BYTES];
    taskENTER_CRITICAL(&s_mux);
    bool all = s_forget_all;
    memcpy(forget, s_forget_req, sizeof(forget));
    memcpy(full, s_full_req, sizeof(full));
    memset(s_forget_req, 0, sizeof(s_forget_req));
    memset(s_full_req, 0, sizeof(s_full_req));
    s_forget_all = false;
    taskEXIT_CRITICAL(&s_mux);
    neighbours_t nb;
    while (xQueueReceive(s_nq, &nb, 0) == pdTRUE) {
        zw_route_add_neighbours(nb.node, nb.mask, nb.len);
    }
    if (all) {
        zw_route_forget(0);
        memset(s_search, 0, sizeof(s_search));
    }
    for (int n = 2; n <= ZW_NODE_MAX; n++) {
        if (bit(forget, n)) {
            zw_route_forget((uint8_t)n);
            memset(&s_search[n], 0, sizeof(s_search[n]));
        }
        if (bit(full, n)) {
            s_search[n].full = true;
        }
    }
}

void zw_nwk_poll(int64_t now)
{
    if (!s_active) {
        if (s_requests) {
            s_requests = false;
            apply_requests();
        }
        if (xQueueReceive(s_q, &s_req, 0) == pdTRUE) {
            s_active = true;
            s_start = now;
            s_sends = 0;
            s_attempt = 0;
            s_tried_routed = false;
            s_searched = false;
            s_npaths = zw_route_candidates(s_req.dst, s_paths, ZW_PATHS_PER_NODE);
            start_attempt();
        }
        return;
    }
    switch (s_state) {
    case N_MAC: {
        if (zw_mac_busy()) {
            return;
        }
        int sends = 0;
        zw_status_t st = zw_mac_result(&sends);
        s_sends += sends;
        if (path()->nrep == 0) {
            if (st == ZW_NO_ACK) {
                zw_route_result(s_req.dst, path(), false);
                next_attempt();
            } else {
                finish(st);                 /* an ACK also taught the table */
            }
        } else if (st == ZW_OK) {
            s_state = N_WAIT_RACK;
            s_deadline = now + RACK_WAIT_MS(path()->nrep) * 1000LL;
        } else {
            finish(st);
        }
        return;
    }
    case N_WAIT_RACK:
        if (now < s_deadline) {
            return;
        }
        if (s_rsends >= ROUTED_SENDS) {
            zw_route_result(s_req.dst, path(), false);
            next_attempt();
            return;
        }
        s_state = N_BACKOFF;
        s_deadline = now + zw_mac_backoff_us();
        return;
    case N_BACKOFF:
        if (now >= s_deadline) {
            s_rsends++;
            zw_mac_submit(&s_job);          /* the same frame, same seq */
            s_state = N_MAC;
        }
        return;
    }
}

static bool same_route(const zw_frame_t *f, const zw_path_t *p)
{
    return f->nrep == p->nrep && memcmp(f->route, p->rep, p->nrep) == 0;
}

void zw_nwk_deliver(const zw_frame_t *f, const radio_frame_t *rf)
{
    if (!s_rx_cb) {
        return;
    }
    zw_rx_t rx = {
        .src = f->src,
        .broadcast = f->dst == ZW_NODE_BROADCAST,
        .payload = f->payload,
        .payload_len = f->payload_len,
        .rssi_dbm = rf->rssi_dbm,
    };
    if (f->has_route && f->nrep <= ZW_ROUTE_MAX) {
        rx.nrep = f->nrep;
        memcpy(rx.route, f->route, f->nrep);
    }
    s_rx_cb(&rx);
}

void zw_nwk_rx(const zw_frame_t *f, const radio_frame_t *rf, bool dup)
{
    if (f->rflags & ZW_RFLAG_INBOUND) {
        /* A routed ACK or error for a frame of ours (the route table has
         * already counted it, zw_route_observe). It can also arrive while a
         * resend waits for a clear channel, which it is keeping busy itself:
         * the resend is dropped. */
        if (!(f->rflags & (ZW_RFLAG_ACK | ZW_RFLAG_ERROR)) || !s_active ||
            path()->nrep == 0 || f->src != s_req.dst || zw_seq(f) != s_job.seq ||
            !same_route(f, path())) {
            return;
        }
        if (s_state == N_MAC) {
            s_sends += zw_mac_cancel();
        }
        if (f->rflags & ZW_RFLAG_ERROR) {
            next_attempt();
        } else {
            finish(ZW_OK);
        }
        return;
    }

    /* Routed data for node 1: a routed ACK back over the same route, same seq,
     * hop n-1 (it starts at the last repeater), also for a repeat. */
    uint8_t buf[ZW_FRAME_MAX];
    size_t n = zw_build_routed(buf, sizeof(buf), zw_home, ZW_OWN_NODE, f->src, zw_seq(f), 0,
                               ZW_RFLAG_INBOUND | ZW_RFLAG_ACK, f->nrep, f->nrep - 1, f->route,
                               NULL, 0);
    if (n) {
        zw_mac_send_now(buf, n, rf->end_us, true, false);
        zw_mac_hold(ROUTED_ACK_QUIET_MS);
    }
    if (!dup) {
        zw_nwk_deliver(f, rf);
    }
}

zw_status_t zw_send(uint8_t dst, const uint8_t *payload, size_t len, zw_result_t *res)
{
    zw_result_t local;
    if (!s_q || dst == 0 || dst > ZW_NODE_MAX || dst == ZW_OWN_NODE || len > ZW_PAYLOAD_MAX) {
        return ZW_FAIL;
    }
    StaticSemaphore_t sem_buf;
    req_t r = { .dst = dst, .len = len, .res = res ? res : &local };
    memcpy(r.payload, payload, len);
    r.done = xSemaphoreCreateBinaryStatic(&sem_buf);
    xQueueSend(s_q, &r, portMAX_DELAY);
    zw_mac_wake();
    xSemaphoreTake(r.done, portMAX_DELAY);
    return r.res->status;
}

static void request_for(uint8_t *mask, uint8_t node)
{
    taskENTER_CRITICAL(&s_mux);
    mask[node >> 3] |= 1u << (node & 7);
    s_requests = true;
    taskEXIT_CRITICAL(&s_mux);
    zw_mac_wake();
}

void zw_forget_routes(uint8_t node)
{
    if (node == 0) {
        taskENTER_CRITICAL(&s_mux);
        s_forget_all = true;
        s_requests = true;
        taskEXIT_CRITICAL(&s_mux);
        zw_mac_wake();
    } else if (node <= ZW_NODE_MAX && node != ZW_OWN_NODE) {
        request_for(s_forget_req, node);
    }
}

void zw_search_next(uint8_t node)
{
    if (node && node <= ZW_NODE_MAX && node != ZW_OWN_NODE) {
        request_for(s_full_req, node);
    }
}

void zw_add_neighbours(uint8_t node, const uint8_t *mask, size_t len)
{
    neighbours_t nb = { .node = node, .len = (uint8_t)(len < ZW_MASK_BYTES ? len : ZW_MASK_BYTES) };
    memcpy(nb.mask, mask, nb.len);
    if (s_nq && xQueueSend(s_nq, &nb, 0) == pdTRUE) {
        taskENTER_CRITICAL(&s_mux);
        s_requests = true;
        taskEXIT_CRITICAL(&s_mux);
        zw_mac_wake();
    }
}
