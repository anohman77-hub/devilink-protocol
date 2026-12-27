/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * Listening mode: feeds the sniffer from the radio, reports what it finds, and
 * keeps the confirmed results in flash.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "store.h"

static const char *TAG = "sniff";

static SemaphoreHandle_t s_lock;
static sniff_t          *s_sniff;

sniff_t *sniff_app_lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    return s_sniff;
}

void sniff_app_unlock(void)
{
    xSemaphoreGive(s_lock);
}

/* ---- results to flash --------------------------------------------------- */

/* The room an RS or FT is in, or NULL. */
static ctl_room_t *room_with(store_t *st, uint8_t ft, uint8_t rs)
{
    for (int i = 0; i < st->n_rooms; i++) {
        if ((ft && st->rooms[i].ft == ft) || (rs && st->rooms[i].rs == rs)) {
            return &st->rooms[i];
        }
    }
    return NULL;
}

static void store_nodes(store_t *st, const sniff_t *s)
{
    st->n_nodes = 0;
    for (int i = 0; i < SNIFF_NODES && st->n_nodes < STORE_NODES; i++) {
        const sniff_node_t *n = &s->nodes[i];
        if (!n->id || n->kind == SNIFF_UNKNOWN) {
            continue;
        }
        if (!n->replaced_by) {
            st->nodes[st->n_nodes++] = (store_node_t){ n->id, n->kind, n->flag };
            continue;
        }
        ctl_room_t *room = room_with(st, 0, n->id);
        if (!room) {
            continue;
        }
        if (room->fixed_nodes) {
            ESP_LOGW(TAG, "RS %u is now node %u, but %s was typed in: change it with `room`",
                     n->id, n->replaced_by, room->name);
        } else if (!room_with(st, 0, n->replaced_by)) {
            ESP_LOGI(TAG, "%s: RS %u is now node %u", room->name, n->id, n->replaced_by);
            room->rs = n->replaced_by;
        }
    }
}

static void store_rooms(store_t *st, const sniff_t *s)
{
    for (int i = 0; i < SNIFF_NODES; i++) {
        const sniff_node_t *n = &s->nodes[i];
        if (!n->id || n->kind != SNIFF_RS || n->replaced_by || !n->partner) {
            continue;
        }
        ctl_room_t *by_rs = room_with(st, 0, n->id), *by_ft = room_with(st, n->partner, 0);
        if (by_rs && by_rs == by_ft) {
            continue;
        }
        if ((by_rs && by_rs->fixed_nodes) || (by_ft && by_ft->fixed_nodes)) {
            continue;
        }
        if (by_rs) {
            by_rs->ft = n->partner;
            if (by_ft) {
                by_ft->ft = 0;          /* that room's FT turned out to be another */
            }
        } else if (by_ft) {
            by_ft->rs = n->id;
        } else if (st->n_rooms < CTL_ROOMS_MAX) {
            char name[CTL_NAME_LEN];
            snprintf(name, sizeof(name), "Room %u", (unsigned)(st->n_rooms + 1));
            ctl_room_defaults(&st->rooms[st->n_rooms++], name, n->partner, n->id);
        }
        ESP_LOGI(TAG, "RS %u and FT %u share a room (%s)", n->id, n->partner,
                 n->how == SNIFF_PAIR_BUTTON ? "a button press" : "same floor temperature");
    }
    for (int i = 0; i < SNIFF_NODES; i++) {
        const sniff_node_t *n = &s->nodes[i];
        ctl_room_t *room = n->id && n->kind == SNIFF_RS && !n->replaced_by
                           ? room_with(st, 0, n->id) : NULL;
        if (!room || room->fixed_settings) {
            continue;
        }
        if (n->on >= 0) {
            room->on = n->on;
        }
        if (n->setpoint) {
            room->setpoint = n->setpoint;
        }
        if (n->min && n->max > n->min) {
            room->min = n->min;
            room->max = n->max;
        }
    }
}

/* With the sniffer locked. */
void sniff_app_store(uint32_t ev)
{
    const sniff_t *s = s_sniff;
    if (!ev) {
        return;
    }
    if (ev & SNIFF_EV_HOME) {
        ESP_LOGI(TAG, "home ID %08lX", (unsigned long)s->home);
    }
    if (ev & SNIFF_EV_CONFLICT) {
        ESP_LOGW(TAG, "a second DEVIlink network is in range, %08lX beside %08lX: choose with "
                 "`home`", (unsigned long)s->other_home, (unsigned long)s->home);
    }
    if (ev & SNIFF_EV_KEY_HEARD) {
        ESP_LOGI(TAG, "a network key was sent; checking it against other frames");
    }
    if (ev & SNIFF_EV_KEY) {
        ESP_LOGI(TAG, "the network key is known and proven: `key` shows it");
    }

    store_t *st = store_lock();
    static store_t before;
    before = *st;
    if (st->home != s->home) {
        /* another network: nothing kept applies to it */
        st->n_nodes = 0;
        st->n_rooms = 0;
        st->key_ok = false;
        memset(st->key, 0, sizeof(st->key));
        store_erase_routes();
    }
    st->home = s->home;
    st->home_manual = s->home_manual;
    if (s->key_ok) {
        st->key_ok = true;
        memcpy(st->key, s->key, sizeof(st->key));
    }
    store_nodes(st, s);
    store_rooms(st, s);
    store_unlock(memcmp(&before, st, sizeof(before)) != 0);
}

/* ---- the task ----------------------------------------------------------- */

static void task(void *arg)
{
    (void)arg;
    int64_t tick = 0;
    radio_frame_t f;
    while (1) {
        if (radio_rx_poll(&f)) {
            sniff_t *s = sniff_app_lock();
            sniff_app_store(sniff_frame(s, f.data, f.len, f.rssi_dbm, f.end_us));
            sniff_app_unlock();
            app_raw_frame(&f);
        } else if (!radio_rx_busy()) {
            int64_t now = esp_timer_get_time();
            if (now >= tick) {
                tick = now + 1000000;
                sniff_t *s = sniff_app_lock();
                sniff_app_store(sniff_tick(s, now));
                sniff_app_unlock();
            }
            vTaskDelay(1);
        }
    }
}

esp_err_t sniff_app_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_sniff = calloc(1, sizeof(*s_sniff));
    ESP_RETURN_ON_FALSE(s_lock && s_sniff, ESP_ERR_NO_MEM, TAG, "no memory");
    sniff_init(s_sniff);

    store_t *st = store_lock();
    if (st->home) {
        sniff_restore(s_sniff, st->home, st->home_manual, st->key_ok ? st->key : NULL);
    }
    for (int i = 0; i < st->n_nodes; i++) {
        sniff_restore_node(s_sniff, st->nodes[i].id, st->nodes[i].kind, st->nodes[i].flag);
    }
    for (int i = 0; i < st->n_rooms; i++) {
        sniff_restore_pair(s_sniff, st->rooms[i].rs, st->rooms[i].ft);
    }
    store_unlock(false);

    radio_status_t radio;
    radio_get_status(&radio);
    if (!radio.present) {
        return ESP_OK;
    }
    ESP_LOGI(TAG, "listening only: nothing is transmitted. `sniff` shows what is known");
    return xTaskCreate(task, "sniff", 6144, NULL, 6, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
