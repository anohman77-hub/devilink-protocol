/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/* NVS blobs in RAM: the namespace is ignored. */
#pragma once
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"

typedef int nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
#define ESP_ERR_NVS_NOT_FOUND   0x1102
#define ESP_ERR_INVALID_SIZE    0x104

static struct { char key[16]; void *data; size_t len; } stub_nvs[8];

static inline int stub_nvs_find(const char *key)
{
    for (int i = 0; i < 8; i++) {
        if (stub_nvs[i].data && strcmp(stub_nvs[i].key, key) == 0) {
            return i;
        }
    }
    return -1;
}
static inline esp_err_t nvs_open(const char *ns, nvs_open_mode_t m, nvs_handle_t *h)
{
    (void)ns; (void)m;
    *h = 1;
    return ESP_OK;
}
static inline void nvs_close(nvs_handle_t h) { (void)h; }
static inline esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
static inline esp_err_t nvs_erase_key(nvs_handle_t h, const char *key)
{
    (void)h;
    int i = stub_nvs_find(key);
    if (i < 0) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    free(stub_nvs[i].data);
    stub_nvs[i].data = NULL;
    return ESP_OK;
}
static inline esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *d, size_t len)
{
    nvs_erase_key(h, key);
    for (int i = 0; i < 8; i++) {
        if (!stub_nvs[i].data) {
            strncpy(stub_nvs[i].key, key, 15);
            stub_nvs[i].data = malloc(len);
            memcpy(stub_nvs[i].data, d, len);
            stub_nvs[i].len = len;
            return ESP_OK;
        }
    }
    return ESP_ERR_NO_MEM;
}
static inline esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *d, size_t *len)
{
    (void)h;
    int i = stub_nvs_find(key);
    if (i < 0) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (d) {
        if (*len < stub_nvs[i].len) {
            return ESP_ERR_INVALID_SIZE;
        }
        memcpy(d, stub_nvs[i].data, stub_nvs[i].len);
    }
    *len = stub_nvs[i].len;
    return ESP_OK;
}
