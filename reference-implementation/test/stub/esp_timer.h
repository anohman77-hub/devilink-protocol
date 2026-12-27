/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
#pragma once
#include <stdint.h>
extern int64_t stub_now_us;     /* the test's clock */
static inline int64_t esp_timer_get_time(void) { return stub_now_us; }
