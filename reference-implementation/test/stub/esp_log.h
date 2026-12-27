/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
#pragma once
/* The arguments are still compiled, so formats and variables are checked. */
#include <stdio.h>
#define STUB_LOG(tag, ...) do { if (0) { printf("%s: ", tag); printf(__VA_ARGS__); } } while (0)
#define ESP_LOGE(tag, ...) STUB_LOG(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) STUB_LOG(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) STUB_LOG(tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) STUB_LOG(tag, __VA_ARGS__)
