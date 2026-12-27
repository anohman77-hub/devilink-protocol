/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * Z-Wave protocol command class 0x01 frames that node 1 exchanges with a
 * lost RS: parse what it sends, build what the CC answers.
 *
 * Plain C, no ESP-IDF calls: tested on a PC by test/host_test.c. Layouts from
 * zwave-js (packages/cc, ZWaveProtocolCC.ts), confirmed on air
 * (devilink-protocol-specification.md, section 9.2). Node masks are Z-Wave's
 * own: bit i of byte k is node 8k + i + 1.
 *
 *   Lost                 01 16 <node>
 *   AcceptLost           01 17 05            05 accepted, 04 not
 *   FindNodesInRange     01 04 <len> <mask>  len bits 4-0; bit 7 = a speed byte follows
 *   GetNodesInRange      01 05
 *   RangeInfo            01 06 <len> <mask> [wake-up]
 *   CommandComplete      01 07 <seq>
 *   TransferEnd          01 0B <status>      the CC sends 02
 *   AssignReturnRoute    01 0C <dest> <index << 4 | nrep> <repeaters> <speed << 3 | wake << 1>
 *   AssignSUCReturnRoute 01 14 (as AssignReturnRoute)
 *   StaticRouteRequest   01 15 <5 node ids, 0-padded>
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZWP_CLASS               0x01
#define ZWP_REQUEST_NIF         0x02
#define ZWP_FIND_NODES          0x04
#define ZWP_GET_NODES           0x05
#define ZWP_RANGE_INFO          0x06
#define ZWP_COMMAND_COMPLETE    0x07
#define ZWP_TRANSFER_END        0x0B
#define ZWP_ASSIGN_RETURN_ROUTE 0x0C
#define ZWP_ASSIGN_SUC_ROUTE    0x14
#define ZWP_STATIC_ROUTE_REQ    0x15
#define ZWP_LOST                0x16
#define ZWP_ACCEPT_LOST         0x17

#define ZWP_ROUTES              4       /* return-route slots an RS keeps */
#define ZWP_MASK_MAX            29      /* 232 nodes */
#define ZWP_STATIC_NODES        5

/* One return route: to `dest` (0 = an empty slot), direct or via `rep`. */
typedef struct {
    uint8_t dest;
    uint8_t nrep;           /* 0 or 1: the original CC never gives a longer one */
    uint8_t rep;
} zwp_route_t;

typedef struct {
    uint8_t cmd;
    uint8_t node;                       /* Lost: the lost node */
    uint8_t mask_len;                   /* RangeInfo */
    uint8_t mask[ZWP_MASK_MAX];
    uint8_t nodes[ZWP_STATIC_NODES];    /* StaticRouteRequest, 0-padded */
} zwp_msg_t;

/* A class 0x01 payload from `src`. False if it isn't one, or is malformed:
 * a Lost naming another node than its sender, a mask longer than the frame. */
bool zwp_parse(const uint8_t *p, size_t len, uint8_t src, zwp_msg_t *out);

/* Builders: each returns the payload length, or 0 if it doesn't fit `cap`. */
size_t zwp_accept_lost(uint8_t *out, size_t cap);
size_t zwp_find_nodes(uint8_t *out, size_t cap, const uint8_t *mask, size_t mask_len);
size_t zwp_get_nodes(uint8_t *out, size_t cap);
size_t zwp_transfer_end(uint8_t *out, size_t cap);
/* `cmd` ZWP_ASSIGN_SUC_ROUTE or ZWP_ASSIGN_RETURN_ROUTE. The speed byte is
 * the original CC's: 40k in slot 0, 9.6k in the others. */
size_t zwp_assign_route(uint8_t *out, size_t cap, uint8_t cmd, int slot, const zwp_route_t *r);

/* The bytes of `mask` up to its last set one (0 if empty). */
size_t zwp_mask_trim(const uint8_t *mask, size_t len);
bool   zwp_mask_has(const uint8_t *mask, size_t len, uint8_t node);

#ifdef __cplusplus
}
#endif
