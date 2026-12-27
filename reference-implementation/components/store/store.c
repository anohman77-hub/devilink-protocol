/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
#include "store.h"

#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "store";

#define NAMESPACE       "devilink"
#define KEY             "store"
#define ROUTES_NS       "zw"        /* components/zwave/zw_route.c */
#define VERSION         1           /* a record of another version is ignored */
#define DELAY_US        (10 * 1000000LL)

static SemaphoreHandle_t s_lock;
static SemaphoreHandle_t s_writer;      /* one flash write at a time */
static store_t           s_store;
static int64_t           s_save_at;     /* 0 = nothing to save */

esp_err_t store_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_writer = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_lock && s_writer, ESP_ERR_NO_MEM, TAG, "mutex");
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS is unusable (%s): erased", esp_err_to_name(err));
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "erase");
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "NVS");

    nvs_handle_t h;
    size_t len = sizeof(s_store);
    err = nvs_open(NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_OK) {
        err = nvs_get_blob(h, KEY, &s_store, &len);
        nvs_close(h);
    }
    if (err != ESP_OK || len != sizeof(s_store) || s_store.version != VERSION ||
        s_store.n_nodes > STORE_NODES || s_store.n_rooms > CTL_ROOMS_MAX) {
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "the stored record can't be used: starting empty");
        }
        memset(&s_store, 0, sizeof(s_store));
        s_store.version = VERSION;
    }
    return ESP_OK;
}

store_t *store_lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    return &s_store;
}

void store_unlock(bool changed)
{
    if (changed && !s_save_at) {
        s_save_at = esp_timer_get_time() + DELAY_US;
    }
    xSemaphoreGive(s_lock);
}

esp_err_t store_save(void)
{
    static store_t copy;            /* the flash write is slow: not under the lock */
    xSemaphoreTake(s_writer, portMAX_DELAY);
    store_lock();
    bool todo = s_save_at != 0;
    copy = s_store;
    s_save_at = 0;
    store_unlock(false);

    esp_err_t err = ESP_OK;
    if (todo) {
        nvs_handle_t h;
        err = nvs_open(NAMESPACE, NVS_READWRITE, &h);
        if (err == ESP_OK) {
            err = nvs_set_blob(h, KEY, &copy, sizeof(copy));
            if (err == ESP_OK) {
                err = nvs_commit(h);
            }
            nvs_close(h);
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "could not save: %s", esp_err_to_name(err));
            store_lock();
            store_unlock(true);     /* again later */
        }
    }
    xSemaphoreGive(s_writer);
    return err;
}

void store_poll(void)
{
    store_lock();
    bool due = s_save_at && esp_timer_get_time() >= s_save_at;
    store_unlock(false);
    if (due) {
        store_save();
    }
}

static esp_err_t erase(const char *ns)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(ns, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_erase_all(h);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    return err;
}

void store_erase_routes(void)
{
    erase(ROUTES_NS);
}

esp_err_t store_erase(void)
{
    store_lock();
    memset(&s_store, 0, sizeof(s_store));
    s_store.version = VERSION;
    s_save_at = 0;
    store_unlock(false);
    erase(ROUTES_NS);
    return erase(NAMESPACE);
}
