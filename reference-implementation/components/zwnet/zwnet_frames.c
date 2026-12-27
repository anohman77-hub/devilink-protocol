/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/* Z-Wave protocol class 0x01 frames: see zwnet_frames.h. */
#include "zwnet_frames.h"

#include <string.h>

#define SPEED_9K6   (0x1 << 3)
#define SPEED_40K   (0x2 << 3)

bool zwp_mask_has(const uint8_t *mask, size_t len, uint8_t node)
{
    return node >= 1 && (size_t)(node - 1) < len * 8 &&
           (mask[(node - 1) >> 3] & (1u << ((node - 1) & 7)));
}

size_t zwp_mask_trim(const uint8_t *mask, size_t len)
{
    while (len && !mask[len - 1]) {
        len--;
    }
    return len;
}

bool zwp_parse(const uint8_t *p, size_t len, uint8_t src, zwp_msg_t *out)
{
    if (len < 2 || p[0] != ZWP_CLASS) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->cmd = p[1];
    switch (p[1]) {
    case ZWP_LOST:
        /* only a node can say it is lost */
        if (len < 3 || p[2] != src) {
            return false;
        }
        out->node = p[2];
        return true;
    case ZWP_RANGE_INFO: {
        if (len < 3) {
            return false;
        }
        size_t n = p[2] & 0x1F;
        if (n > ZWP_MASK_MAX || 3 + n > len) {
            return false;
        }
        out->mask_len = (uint8_t)n;
        memcpy(out->mask, &p[3], n);
        return true;
    }
    case ZWP_STATIC_ROUTE_REQ:
        if (len < 2 + ZWP_STATIC_NODES) {
            return false;
        }
        memcpy(out->nodes, &p[2], ZWP_STATIC_NODES);
        return true;
    default:
        return true;        /* CommandComplete and the rest: the command is enough */
    }
}

static size_t put(uint8_t *out, size_t cap, const uint8_t *b, size_t n)
{
    if (n > cap) {
        return 0;
    }
    memcpy(out, b, n);
    return n;
}

size_t zwp_accept_lost(uint8_t *out, size_t cap)
{
    return put(out, cap, (const uint8_t[]){ ZWP_CLASS, ZWP_ACCEPT_LOST, 0x05 }, 3);
}

size_t zwp_find_nodes(uint8_t *out, size_t cap, const uint8_t *mask, size_t mask_len)
{
    if (mask_len > ZWP_MASK_MAX || cap < 3 + mask_len) {
        return 0;
    }
    /* no speed byte, as the CC sends it (bit 7 clear) */
    out[0] = ZWP_CLASS;
    out[1] = ZWP_FIND_NODES;
    out[2] = (uint8_t)mask_len;
    memcpy(&out[3], mask, mask_len);
    return 3 + mask_len;
}

size_t zwp_get_nodes(uint8_t *out, size_t cap)
{
    return put(out, cap, (const uint8_t[]){ ZWP_CLASS, ZWP_GET_NODES }, 2);
}

size_t zwp_transfer_end(uint8_t *out, size_t cap)
{
    return put(out, cap, (const uint8_t[]){ ZWP_CLASS, ZWP_TRANSFER_END, 0x02 }, 3);
}

size_t zwp_assign_route(uint8_t *out, size_t cap, uint8_t cmd, int slot, const zwp_route_t *r)
{
    if (slot < 0 || slot >= ZWP_ROUTES || r->nrep > 1 || cap < 5u + r->nrep) {
        return 0;
    }
    size_t n = 0;
    out[n++] = ZWP_CLASS;
    out[n++] = cmd;
    out[n++] = r->dest;
    out[n++] = (uint8_t)(slot << 4 | r->nrep);
    if (r->nrep) {
        out[n++] = r->rep;
    }
    out[n++] = slot == 0 ? SPEED_40K : SPEED_9K6;
    return n;
}
