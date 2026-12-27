/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * The lost-RS exchange (zwnet.h), as the original CC runs it with RS 3:
 *
 *   3 -> 1   Lost(3)
 *   1 -> 3   AcceptLost                     ~100 ms later
 *   1 -> 3   FindNodesInRange(listening)
 *   3 -> 1   CommandComplete                1.0-1.5 s later
 *   1 -> 3   GetNodesInRange
 *   3 -> 1   RangeInfo(neighbours)
 *   1 -> 3   4x AssignSUCReturnRoute, TransferEnd
 *   3 -> 1   StaticRouteRequest(1)          ~1 s later
 *   1 -> 3   4x AssignSUCReturnRoute, 4x AssignReturnRoute, TransferEnd
 *
 * The RS's very first frame, RequestNodeInformationFrame without ACK Req, is
 * never answered by the CC, and not here either.
 */
#include "zwnet.h"

#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "zwnet";

#define QUEUE_LEN           6
#define TASK_STACK          4096
#define TASK_PRIO           4
#define TASK_CORE           0
/* FindNodesInRange -> CommandComplete takes 1.0-1.5 s */
#define COMPLETE_WAIT_MS    5000
#define RANGE_WAIT_MS       2000

typedef struct {
    uint8_t src;
    uint8_t len;
    uint8_t data[ZW_PAYLOAD_MAX];
} msg_t;

static QueueHandle_t s_q;

/* The last RangeInfo, for the StaticRouteRequest that follows it: the link
 * graph has it too, but only once the link-layer task has applied it. */
static uint8_t s_last_node;
static uint8_t s_last_mask[ZWP_MASK_MAX];
static uint8_t s_last_len;

static bool send(uint8_t node, const uint8_t *pl, size_t n, const char *what)
{
    zw_status_t st = n ? zw_send(node, pl, n, NULL) : ZW_FAIL;
    if (st != ZW_OK) {
        ESP_LOGW(TAG, "%s to %u: %s; exchange abandoned", what, node, zw_status_name(st));
        return false;
    }
    return true;
}

/* The next frame from `node` with command `cmd`, within `ms`. Anything else
 * that comes meanwhile is dropped: an RS repeats what goes unanswered. */
static bool wait_for(uint8_t node, uint8_t cmd, int ms, zwp_msg_t *m)
{
    int64_t until = esp_timer_get_time() + ms * 1000LL;
    msg_t in;
    while (1) {
        int64_t left = until - esp_timer_get_time();
        if (left <= 0 || xQueueReceive(s_q, &in, pdMS_TO_TICKS(left / 1000) + 1) != pdTRUE) {
            return false;
        }
        if (zwp_parse(in.data, in.len, in.src, m) && in.src == node && m->cmd == cmd) {
            return true;
        }
        ESP_LOGI(TAG, "busy with %u: command %02x from %u dropped", node, in.data[1], in.src);
    }
}

static void describe(char *buf, size_t cap, const zwp_route_t *r, int n)
{
    int k = 0;
    buf[0] = 0;
    for (int i = 0; i < n && k < (int)cap; i++) {
        k += r[i].nrep ? snprintf(buf + k, cap - k, "%svia %u", i ? ", " : "", r[i].rep)
                       : snprintf(buf + k, cap - k, "%sdirect", i ? ", " : "");
    }
    if (!n) {
        snprintf(buf, cap, "none");
    }
}

/* The routes, as `cmd` frames, slot by slot, then optionally TransferEnd. */
static bool send_routes(uint8_t node, uint8_t cmd, const zwp_route_t *r)
{
    for (int i = 0; i < ZWP_ROUTES; i++) {
        uint8_t pl[8];
        if (!send(node, pl, zwp_assign_route(pl, sizeof(pl), cmd, i, &r[i]),
                  cmd == ZWP_ASSIGN_SUC_ROUTE ? "SUC return route" : "return route")) {
            return false;
        }
    }
    return true;
}

static bool transfer_end(uint8_t node)
{
    uint8_t pl[4];
    return send(node, pl, zwp_transfer_end(pl, sizeof(pl)), "TransferEnd");
}

static void routes_for(uint8_t node, zwp_route_t r[ZWP_ROUTES], char *line, size_t cap)
{
    bool have = s_last_node == node;
    int n = zwnet_return_routes(node, have ? s_last_mask : NULL, have ? s_last_len : 0, r);
    describe(line, cap, r, n);
}

static void lost(uint8_t node)
{
    uint8_t pl[ZW_PAYLOAD_MAX];
    ESP_LOGI(TAG, "lost %u: accepting", node);
    if (!send(node, pl, zwp_accept_lost(pl, sizeof(pl)), "AcceptLost")) {
        return;
    }
    /* the listening nodes but the RS itself */
    uint8_t mask[ZWP_MASK_MAX];
    zw_listening_mask(mask, sizeof(mask));
    if (node >= 1 && node <= ZWP_MASK_MAX * 8) {
        mask[(node - 1) >> 3] &= ~(1u << ((node - 1) & 7));
    }
    size_t mlen = zwp_mask_trim(mask, sizeof(mask));
    if (!send(node, pl, zwp_find_nodes(pl, sizeof(pl), mask, mlen), "FindNodesInRange")) {
        return;
    }
    zwp_msg_t m;
    s_last_node = 0;
    if (!wait_for(node, ZWP_COMMAND_COMPLETE, COMPLETE_WAIT_MS, &m)) {
        ESP_LOGW(TAG, "lost %u: no CommandComplete; routes from the link graph", node);
    } else if (send(node, pl, zwp_get_nodes(pl, sizeof(pl)), "GetNodesInRange")) {
        if (wait_for(node, ZWP_RANGE_INFO, RANGE_WAIT_MS, &m)) {
            zw_add_neighbours(node, m.mask, m.mask_len);
            s_last_node = node;
            s_last_len = m.mask_len;
            memcpy(s_last_mask, m.mask, m.mask_len);
            char nb[160];
            int k = 0;
            nb[0] = 0;
            for (int n = 1; n <= m.mask_len * 8 && k < (int)sizeof(nb); n++) {
                if (zwp_mask_has(m.mask, m.mask_len, (uint8_t)n)) {
                    k += snprintf(nb + k, sizeof(nb) - k, " %d", n);
                }
            }
            ESP_LOGI(TAG, "lost %u: neighbours%s", node, nb);
        } else {
            ESP_LOGW(TAG, "lost %u: no RangeInfo; routes from the link graph", node);
        }
    } else {
        return;
    }
    zwp_route_t r[ZWP_ROUTES];
    char line[64];
    routes_for(node, r, line, sizeof(line));
    ESP_LOGI(TAG, "lost %u: return routes %s", node, line);
    if (send_routes(node, ZWP_ASSIGN_SUC_ROUTE, r)) {
        transfer_end(node);
    }
}

static void static_routes(uint8_t node, const zwp_msg_t *m)
{
    bool to_us = false;
    for (int i = 0; i < ZWP_STATIC_NODES; i++) {
        if (m->nodes[i] == ZW_OWN_NODE) {
            to_us = true;
        } else if (m->nodes[i]) {
            ESP_LOGW(TAG, "%u asks for static routes to %u: not served", node, m->nodes[i]);
        }
    }
    if (!to_us) {
        return;
    }
    zwp_route_t r[ZWP_ROUTES];
    char line[64];
    routes_for(node, r, line, sizeof(line));
    ESP_LOGI(TAG, "%u asks for static routes to 1: %s", node, line);
    if (send_routes(node, ZWP_ASSIGN_SUC_ROUTE, r) &&
        send_routes(node, ZWP_ASSIGN_RETURN_ROUTE, r)) {
        transfer_end(node);
    }
}

static void task(void *arg)
{
    (void)arg;
    msg_t in;
    while (1) {
        if (xQueueReceive(s_q, &in, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        zwp_msg_t m;
        if (!zwp_parse(in.data, in.len, in.src, &m)) {
            ESP_LOGW(TAG, "malformed class 0x01 frame from %u", in.src);
            continue;
        }
        switch (m.cmd) {
        case ZWP_LOST:
            lost(in.src);
            break;
        case ZWP_STATIC_ROUTE_REQ:
            static_routes(in.src, &m);
            break;
        default:            /* not answered by the original CC either */
            break;
        }
    }
}

void zwnet_on_rx(const zw_rx_t *rx)
{
    if (!s_q || rx->broadcast || rx->payload_len < 2 || rx->payload_len > ZW_PAYLOAD_MAX) {
        return;
    }
    msg_t m = { .src = rx->src, .len = (uint8_t)rx->payload_len };
    memcpy(m.data, rx->payload, rx->payload_len);
    if (xQueueSend(s_q, &m, 0) != pdTRUE) {
        ESP_LOGW(TAG, "queue full: frame from %u dropped", rx->src);
    }
}

esp_err_t zwnet_start(void)
{
    s_q = xQueueCreate(QUEUE_LEN, sizeof(msg_t));
    ESP_RETURN_ON_FALSE(s_q, ESP_ERR_NO_MEM, TAG, "queue");
    BaseType_t ok = xTaskCreatePinnedToCore(task, "zwnet", TASK_STACK, NULL, TASK_PRIO, NULL,
                                            TASK_CORE);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "task");
    return ESP_OK;
}
