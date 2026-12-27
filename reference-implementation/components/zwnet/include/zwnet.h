/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * Z-Wave network management of node 1: answering an RS that has lost it
 * (devilink-protocol-specification.md, section 9.2).
 *
 * An RS that stops hearing node 1, for example because the CC was away for a
 * while, sends Lost. The CC accepts, has the RS find its neighbours among the
 * listening nodes, and assigns it return routes to node 1; when the RS then
 * asks for static routes, the CC sends them again, as both SUC and plain
 * return routes. zwnet answers the same way. It never starts an exchange.
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "zwave.h"
#include "zwnet_frames.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One task, sending through zw_send(). After zw_start(). */
esp_err_t zwnet_start(void);

/* A class 0x01 frame for node 1; called from the link-layer task. */
void zwnet_on_rx(const zw_rx_t *rx);

/*
 * The CC's return routes from `node` to node 1: slot 0 direct if node 1 is a
 * neighbour, then its neighbours that repeat and reach node 1, ascending, one
 * repeater each. Neighbours are `mask` (its RangeInfo, may be NULL) and the
 * link graph. Returns the slots used; the rest of `out` is empty.
 */
int zwnet_return_routes(uint8_t node, const uint8_t *mask, size_t mask_len,
                        zwp_route_t out[ZWP_ROUTES]);

#ifdef __cplusplus
}
#endif
