/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/* Just enough of ESP-IDF to compile the plain-C parts on a PC. */
#pragma once
typedef int esp_err_t;
#define ESP_OK              0
#define ESP_FAIL            -1
#define ESP_ERR_NO_MEM      0x101
#define ESP_ERR_NOT_FOUND   0x105
static inline const char *esp_err_to_name(esp_err_t e) { return e ? "error" : "ok"; }
