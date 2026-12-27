/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/* The return routes a lost RS is given: see zwnet.h. */
#include <string.h>

#include "zwnet.h"

int zwnet_return_routes(uint8_t node, const uint8_t *mask, size_t mask_len,
                        zwp_route_t out[ZWP_ROUTES])
{
    memset(out, 0, ZWP_ROUTES * sizeof(out[0]));
    int n = 0;
    if ((mask && zwp_mask_has(mask, mask_len, ZW_OWN_NODE)) || zw_linked(node, ZW_OWN_NODE)) {
        out[n++] = (zwp_route_t){ .dest = ZW_OWN_NODE };
    }
    for (int r = 2; r <= ZW_NODE_MAX && n < ZWP_ROUTES; r++) {
        bool near = (mask && zwp_mask_has(mask, mask_len, (uint8_t)r)) || zw_linked(node, r);
        if (r != node && near && zw_is_repeater(r) && zw_linked(r, ZW_OWN_NODE)) {
            out[n++] = (zwp_route_t){ .dest = ZW_OWN_NODE, .nrep = 1, .rep = (uint8_t)r };
        }
    }
    return n;
}
