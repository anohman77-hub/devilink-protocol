/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "radio.h"
#include "sniffer.h"

/* app_main.c */

/* The mode this run is in. It changes only by a restart. */
bool app_is_controller(void);

/* `raw on`: every frame, decoded, on the console. */
extern volatile bool app_raw;
/* Hands a frame to the printing task: the serial port is slower than the
 * radio, and an ACK can't wait for it. */
void app_raw_frame(const radio_frame_t *f);

/* sniff_app.c: the listening mode */

esp_err_t sniff_app_start(void);
/* The sniffer, locked against its task. Only in listening mode. */
sniff_t *sniff_app_lock(void);
void     sniff_app_unlock(void);
/* After changing the sniffer from the console: what came of it, to flash. */
void     sniff_app_store(uint32_t events);

/* console.c */

esp_err_t console_start(void);
