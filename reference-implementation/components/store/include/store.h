/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * What has to survive a restart: the mode, the home ID, the network key, the
 * nodes and the rooms. One record in RAM, one blob in NVS.
 *
 * The network key is stored in clear. Whoever has the board can read it; use
 * ESP-IDF's flash or NVS encryption if that matters to you.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "ctl_rules.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STORE_NODES     64

typedef struct {
    uint8_t id;
    uint8_t kind;               /* sniff_kind_t */
    uint8_t flag;               /* an RS's id in the CC's device table */
} store_node_t;

typedef struct {
    uint16_t     version;
    bool         controller;    /* the mode: act as the CC, or only listen */
    bool         home_manual;
    uint32_t     home;          /* 0 = not known */
    bool         key_ok;        /* the key is known and proven */
    uint8_t      key[DL_KEY_LEN];
    uint8_t      n_nodes;
    uint8_t      n_rooms;
    store_node_t nodes[STORE_NODES];
    ctl_room_t   rooms[CTL_ROOMS_MAX];
} store_t;

/* Brings up NVS and loads the record; an empty one if there is none. */
esp_err_t store_init(void);

/* The record, locked. Unlock it soon, and say whether you changed it: it is
 * then written within 10 s by store_poll(). */
store_t *store_lock(void);
void     store_unlock(bool changed);

/* Call it every second or so. */
void store_poll(void);

/* Writes any change now, before a restart. */
esp_err_t store_save(void);

/* Forgets everything, the link layer's learned routes included. Restart
 * afterwards. */
esp_err_t store_erase(void);

/* Forgets the learned routes only: they belong to one network. */
void store_erase_routes(void);

#ifdef __cplusplus
}
#endif
