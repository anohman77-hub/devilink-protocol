/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * The Z-Wave link layer of node 1: MAC (ITU-T G.9959 Annex A.4) and routing
 * (devilink-protocol-specification.md, section 2.5).
 *
 * One task owns the radio. It receives, ACKs what is addressed to node 1,
 * filters duplicates, learns routes from all traffic it hears, and runs
 * transmissions: clear channel assessment, sequence numbers, ACK wait, retries
 * with random backoff, and for routed frames the end-to-end routed ACK,
 * falling back to the next known route on a routed error. When every known
 * route to a floor thermostat has failed, it searches for a new one through
 * the other thermostats, as the original CC does.
 *
 * Only for acting as the controller: the sniffer reads the radio directly and
 * never starts this. Whether anything goes on air is radio_tx_enable()'s
 * decision; with it off, nothing is ACKed and every send fails with ZW_TX_OFF.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "radio.h"
#include "zw_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 64 - 10 header and checksum - (2 + 4) routing: fits a route of 4 repeaters. */
#define ZW_PAYLOAD_MAX      48

typedef enum {
    ZW_OK,
    ZW_NO_ACK,          /* direct: no MAC ACK after 1 + 2 sends */
    ZW_NO_CCA,          /* the channel stayed busy */
    ZW_ROUTE_FAILED,    /* every route tried, routed error or no routed ACK */
    ZW_TX_OFF,          /* radio_tx_enable() is off: not sent */
    ZW_FAIL,            /* bad argument or radio error */
} zw_status_t;

/* A frame for node 1, after ACK and duplicate filtering. */
typedef struct {
    uint8_t        src;
    bool           broadcast;
    const uint8_t *payload;
    size_t         payload_len;
    int8_t         rssi_dbm;
    uint8_t        nrep;                    /* 0 = it came direct */
    uint8_t        route[ZW_ROUTE_MAX];     /* as carried: src -> node 1 order */
} zw_rx_t;

typedef struct {
    zw_status_t status;
    uint8_t     nrep;                       /* the route that worked, or was last tried */
    uint8_t     route[ZW_ROUTE_MAX];
    int         attempts;                   /* routes tried */
    int         sends;                      /* frames put on air, all routes */
    int         ms;
} zw_result_t;

/* Called from the link-layer task: keep them short, and never zw_send() here. */
typedef void (*zw_rx_cb_t)(const zw_rx_t *rx);          /* frames for node 1 */
typedef void (*zw_frame_cb_t)(const radio_frame_t *f);  /* every frame, after the MAC's reply */

typedef struct {
    uint32_t      home;         /* the network's home ID */
    zw_auth_cb_t  auth;         /* the payload check for single-bit repair (dl_auth), or NULL */
    zw_rx_cb_t    on_rx;
    zw_frame_cb_t on_frame;     /* or NULL */
} zw_config_t;

/* Starts the task that owns the radio. radio_init() must have succeeded, and
 * nothing else may poll the radio from here on. */
esp_err_t zw_start(const zw_config_t *cfg);

/*
 * Sends `payload` to `dst` as a singlecast, direct or routed by the route
 * table, and blocks until it is acknowledged or every route has failed. Any
 * task but the link layer's own callbacks. `res` may be NULL.
 */
zw_status_t zw_send(uint8_t dst, const uint8_t *payload, size_t len, zw_result_t *res);

const char *zw_status_name(zw_status_t s);

/* The link since boot. */
typedef struct {
    uint32_t rx_good;       /* our home ID, checksum good as read */
    uint32_t rx_repaired;   /* ours, after one bit was put back */
    uint32_t rx_other;      /* the rest: too damaged, noise or another network */
    uint32_t tx_sends;      /* zw_send()s ended */
    uint32_t tx_copies;     /* frames they put on air, every copy on every route */
    uint32_t tx_lost;       /* of the sends: not delivered */
} zw_counts_t;
void zw_get_counts(zw_counts_t *out);

/* Logs the learned route table, the link graph and the repeaters. */
void zw_log_routes(void);

/*
 * Declares `node` an FT: mains powered, so it can repeat for others, and a
 * send to it may search for a route when the known ones fail. A send to any
 * other node (an RS: a reply, asleep soon after) never searches.
 */
void zw_set_listening(uint8_t node, bool on);

/*
 * Declares `node` one of the network's devices that doesn't repeat (an RS).
 * Once any FT is declared, the route learner takes only frames whose nodes are
 * all declared: the 8-bit checksum lets some corrupt frames through, and they
 * name nodes that don't exist.
 */
void zw_set_member(uint8_t node, bool on);

/* Forgets the stored routes to `node`, 0 = every node. The link graph stays,
 * so a search can find them again. */
void zw_forget_routes(uint8_t node);

/* The next send to `node` searches every generated route at once, without the
 * per-send budget or the back-off. */
void zw_search_next(uint8_t node);

/*
 * The link graph, for network management (components/zwnet). Node masks here
 * are Z-Wave's own: bit i of byte k is node 8k + i + 1.
 */
bool zw_linked(uint8_t a, uint8_t b);
bool zw_is_repeater(uint8_t node);
/* Node 1 and every repeater; `len` bytes, the rest of the nodes dropped. */
void zw_listening_mask(uint8_t *mask, size_t len);
/* A node's own neighbour list (its RangeInfo): proven links. */
void zw_add_neighbours(uint8_t node, const uint8_t *mask, size_t len);

#ifdef __cplusplus
}
#endif
