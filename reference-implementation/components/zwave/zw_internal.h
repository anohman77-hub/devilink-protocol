/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/* Shared between the link layer's files; not part of the API. */
#pragma once

#include "zwave.h"

/* ---- route table and search, zw_route.c ---- */

/* A way from node 1 to a node: nrep 0 = direct, else the repeaters in
 * node 1 -> node order. */
typedef struct {
    uint8_t nrep;
    uint8_t rep[ZW_ROUTE_MAX];
} zw_path_t;

#define ZW_PATHS_PER_NODE   5       /* direct + 4 routes */
#define ZW_SEARCH_MAX       96      /* paths a route search generates, at most */
#define ZW_MASK_BYTES       ((ZW_NODE_MAX + 8) / 8)     /* a bit per node 0..232 */

esp_err_t zw_route_init(void);

/* Learns from any frame heard: routes, and the link graph. */
void zw_route_observe(const zw_frame_t *f);

/* Outcome of using `p` to reach `node`. A success adds the path; a failure
 * only counts against a path already kept, so the routes a search tries and
 * drops don't crowd the table. */
void zw_route_result(uint8_t node, const zw_path_t *p, bool ok);

/* The paths to try for `node`, best first. Never empty: with nothing known,
 * direct. */
int zw_route_candidates(uint8_t node, zw_path_t *out, int max);

/* The routes to `node` worth trying that the table doesn't hold, in a fixed
 * order: direct, then routes over proven links, shortest first, then each
 * repeater reachable from node 1 alone, then pairs of them. */
int zw_route_search_paths(uint8_t node, zw_path_t *out, int max);

/* zw_add_neighbours() and zw_forget_routes(), on the link-layer task. */
void zw_route_add_neighbours(uint8_t node, const uint8_t *mask, size_t len);
void zw_route_forget(uint8_t node);

/* Forgets everything, link graph and declarations included. */
void zw_route_clear(void);

/* The table from NVS, after zw_route_init(). Nothing stored is not an error. */
void zw_route_load(void);
/* From the link-layer task: saves the table if it changed, at most every
 * 30 minutes. */
void zw_route_persist(int64_t now_us);

/* ---- MAC, zw_mac.c ---- */

/* The network's home ID (zw_config_t). */
extern uint32_t zw_home;

/* One frame for the MAC to put on air: CCA, then send, then, if want_ack,
 * wait for the MAC ACK with retries and backoff (G.9959 A.4.4.1.4). */
typedef struct {
    uint8_t frame[ZW_FRAME_MAX];
    size_t  len;
    bool    want_ack;
    uint8_t ack_from;
    uint8_t seq;
} zw_mac_job_t;

/* Starts a job; zw_mac_busy() until it ends with zw_mac_result(). */
void zw_mac_submit(const zw_mac_job_t *job);
bool zw_mac_busy(void);
zw_status_t zw_mac_result(int *sends);
/* Drops the job, finished or not; returns the sends it made. */
int zw_mac_cancel(void);

/* A random retransmission delay within 10..40 ms (G.9959 A.4.4.1.4.4). */
int64_t zw_mac_backoff_us(void);

/* The next sequence number for a frame we originate: 1..15, 15 -> 1. */
uint8_t zw_mac_next_seq(void);

/* No job goes on air for the next `ms`; a longer hold already set stands. */
void zw_mac_hold(int ms);

/* An immediate transmission outside the job queue: MAC and routed ACKs, at the
 * plain rate. Waits out the turnaround time after `after_us`, and with `cca` a
 * short clear-channel check first. */
void zw_mac_send_now(const uint8_t *frame, size_t len, int64_t after_us, bool cca,
                     bool low_power);

/* A send ended: zw_get_counts(). */
void zw_mac_count_send(zw_status_t st, int sends);

/* Wakes the link-layer task, e.g. for a new request. */
void zw_mac_wake(void);

/* ---- network layer, zw_nwk.c ---- */

esp_err_t zw_nwk_init(zw_rx_cb_t on_rx);
void zw_nwk_poll(int64_t now);
/* A routed frame whose final destination is node 1. */
void zw_nwk_rx(const zw_frame_t *f, const radio_frame_t *rf, bool dup);
/* A frame for node 1, deduplicated: on to the application. */
void zw_nwk_deliver(const zw_frame_t *f, const radio_frame_t *rf);
