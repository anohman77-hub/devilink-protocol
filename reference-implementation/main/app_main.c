/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * One firmware, two modes. It starts by listening and works out the network
 * (components/sniffer); on the console command `mode cc` it restarts as the
 * network's controller (components/controller).
 *
 * In listening mode nothing here can transmit: the link layer isn't started
 * and radio_tx_enable() is never called.
 */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "controller.h"
#include "devilink.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "store.h"
#include "zwave.h"
#include "zwnet.h"

static const char *TAG = "app";

static bool          s_controller;
static QueueHandle_t s_raw_q;
volatile bool        app_raw;

bool app_is_controller(void)
{
    return s_controller;
}

/* ---- `raw on` ----------------------------------------------------------- */

void app_raw_frame(const radio_frame_t *f)
{
    if (app_raw && s_raw_q) {
        xQueueSend(s_raw_q, f, 0);      /* full: the frame isn't shown */
    }
}

static void raw_task(void *arg)
{
    static dl_pairer_t pair;
    static char line[400];
    radio_frame_t f;
    (void)arg;
    while (xQueueReceive(s_raw_q, &f, portMAX_DELAY) == pdTRUE) {
        store_t *st = store_lock();
        uint8_t key[DL_KEY_LEN];
        bool key_ok = st->key_ok;
        memcpy(key, st->key, sizeof(key));
        store_unlock(false);
        dl_describe(line, sizeof(line), key_ok ? key : NULL, &pair, f.data, f.len);
        printf("%9.3f %4d dBm ", f.end_us / 1e6, f.rssi_dbm);
        for (int i = 0; i < f.len; i++) {
            printf("%02x", f.data[i]);
        }
        printf("\n          %s%s\n", line, f.repaired ? " (one bit repaired)" : "");
    }
}

/* ---- controller mode ---------------------------------------------------- */

static uint8_t s_key[DL_KEY_LEN];

static zw_auth_t auth(const uint8_t *payload, size_t len, size_t *from)
{
    return dl_auth(s_key, payload, len, from);
}

static void on_rx(const zw_rx_t *rx)
{
    if (rx->payload_len && rx->payload[0] == ZWP_CLASS) {
        zwnet_on_rx(rx);        /* an RS that has lost node 1 */
    } else {
        ctl_on_rx(rx);
    }
}

static void on_frame(const radio_frame_t *f)
{
    ctl_on_frame(f);
    app_raw_frame(f);
}

/* A room changed by itself, by a button at its RS for instance. */
static void on_change(int i, const ctl_room_t *room)
{
    store_t *st = store_lock();
    if (i < st->n_rooms) {
        st->rooms[i] = *room;
    }
    store_unlock(true);
}

static esp_err_t controller_start(void)
{
    static ctl_room_t rooms[CTL_ROOMS_MAX];
    store_t *st = store_lock();
    int n = st->n_rooms;
    uint32_t home = st->home;
    bool ok = home && st->key_ok && n > 0;
    memcpy(rooms, st->rooms, sizeof(rooms));
    memcpy(s_key, st->key, sizeof(s_key));
    store_unlock(false);
    if (!ok) {
        ESP_LOGE(TAG, "home ID, key or rooms are missing");
        return ESP_ERR_INVALID_STATE;
    }

    const zw_config_t zw = { .home = home, .auth = auth, .on_rx = on_rx, .on_frame = on_frame };
    ctl_config_t ctl = {
        .gains = { .kp = CONFIG_DEVILINK_KP, .ti_s = CONFIG_DEVILINK_TI_MIN * 60 },
        .on_change = on_change,
    };
    memcpy(ctl.key, s_key, sizeof(ctl.key));
    esp_err_t err = zw_start(&zw);
    if (err != ESP_OK) {
        return err;
    }
    /* Every device known, also one in no room: an FT there gets no heat from
     * us, but it still repeats for the others. */
    st = store_lock();
    for (int i = 0; i < st->n_nodes; i++) {
        if (st->nodes[i].kind == SNIFF_FT) {
            zw_set_listening(st->nodes[i].id, true);
        } else {
            zw_set_member(st->nodes[i].id, true);
        }
    }
    store_unlock(false);
    err = zwnet_start();
    if (err == ESP_OK) err = ctl_start(&ctl, rooms, n);
    return err;
}

/* ---- start -------------------------------------------------------------- */

void app_main(void)
{
    ESP_ERROR_CHECK(store_init());
    store_t *st = store_lock();
    s_controller = st->controller;
    store_unlock(false);
#if !CONFIG_DEVILINK_TX_ALLOWED
    s_controller = false;
#endif

    s_raw_q = xQueueCreate(16, sizeof(radio_frame_t));
    if (s_raw_q) {
        xTaskCreate(raw_task, "raw", 4096, NULL, 2, NULL);
    }

    const radio_config_t radio = {
        .spi_host = SPI2_HOST,
        .pin_sclk = CONFIG_DEVILINK_PIN_SCLK,
        .pin_mosi = CONFIG_DEVILINK_PIN_MOSI,
        .pin_cs = CONFIG_DEVILINK_PIN_CS,
#if CONFIG_DEVILINK_THREE_WIRE
        .pin_miso = -1,
        .three_wire = true,
#else
        .pin_miso = CONFIG_DEVILINK_PIN_MISO,
#endif
        .spi_hz = CONFIG_DEVILINK_SPI_KHZ * 1000,
#if CONFIG_DEVILINK_TX_ASYNC
        .tx_mode = RADIO_TX_ASYNC,
        .pin_gdo0 = CONFIG_DEVILINK_PIN_GDO0,
#else
        .tx_mode = RADIO_TX_5X,
        .pin_gdo0 = -1,
#endif
    };
    esp_err_t err = radio_init(&radio);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "no radio (%s): check the wiring and the pins in menuconfig, then restart",
                 esp_err_to_name(err));
    } else if (s_controller) {
        err = controller_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "the controller did not start (%s)", esp_err_to_name(err));
        }
    }
    if (!s_controller) {
        /* also without a radio, so that the console has something to show */
        ESP_ERROR_CHECK(sniff_app_start());
    }
    ESP_ERROR_CHECK(console_start());

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        store_poll();
    }
}
