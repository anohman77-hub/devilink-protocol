/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * The passive sniffer: works out an existing DEVIlink network from what is on
 * the air. Feed it every frame the radio receives and it finds
 *
 *   1. the home ID;
 *   2. the 128-bit network key, when the CC hands it to a device that is being
 *      included (devilink-protocol-specification.md, section 8.4);
 *   3. which nodes are floor thermostats (FT) and which are room sensors (RS);
 *   4. which FT and RS share a room;
 *   5. each room's settings, when they happen to be sent.
 *
 * It never transmits. Plain C, no ESP-IDF calls: tested on a PC by
 * test/host_test.c against a simulated network.
 *
 * Nothing is believed on the strength of one frame: the checksum is a single
 * XOR byte, so about 1 in 256 corrupt frames passes it, and the MAC doesn't
 * cover the node numbers.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "devilink.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SNIFF_HOMES     8       /* home IDs being counted */
#define SNIFF_NODES     64
#define SNIFF_KEYS      24      /* key candidates being tested */
#define SNIFF_PDUS      8       /* recent PDUs a new candidate is tested on */

/* What sniff_frame() and sniff_tick() report: news since the call before. */
#define SNIFF_EV_HOME       0x01    /* the home ID is known */
#define SNIFF_EV_CONFLICT   0x02    /* a second DEVIlink network is in range */
#define SNIFF_EV_KEY_HEARD  0x04    /* a key was sent; now being checked */
#define SNIFF_EV_KEY        0x08    /* the key is known and proven */
#define SNIFF_EV_NODE       0x10    /* a node's kind became known, or it was replaced */
#define SNIFF_EV_PAIR       0x20    /* an RS's room partner became known */
#define SNIFF_EV_SETTING    0x40    /* a room setting was heard */

typedef struct {
    uint32_t home;
    uint32_t frames;        /* with a good checksum; 0 = a free entry */
    uint32_t devilink;      /* of them, 91 00 02 to or from node 1 */
    int64_t  last_us;
} sniff_home_t;

typedef enum { SNIFF_UNKNOWN, SNIFF_FT, SNIFF_RS } sniff_kind_t;

typedef enum {
    SNIFF_PAIR_NONE,
    SNIFF_PAIR_FLOOR,       /* the floor temperatures agree */
    SNIFF_PAIR_BUTTON,      /* a button press at the RS reached this FT */
} sniff_how_t;

typedef struct {
    uint8_t  id;            /* 0 = a free entry */
    uint8_t  kind;          /* sniff_kind_t, once settled */
    uint8_t  ft_votes;
    uint8_t  rs_votes;
    int8_t   rssi;          /* of its last frame heard direct */
    uint8_t  replaced_by;   /* RS: included again as this node; 0 = no */
    int64_t  first_us;      /* its first frame, sent or received */
    int64_t  last_us;       /* its last one */

    int16_t  temp;          /* FT: floor; RS: air. 1/100 C, 0 = not heard */
    int64_t  temp_us;

    /* RS only */
    uint8_t  flag;          /* its id in the CC's device table: survives re-inclusion */
    uint8_t  flag_seen;     /* requests in a row with that flag */
    int64_t  sent_us;       /* its own last request */
    uint8_t  partner;       /* the FT in the same room, 0 = not known */
    uint8_t  how;           /* sniff_how_t */
    int8_t   on;            /* 1 on, 0 heat off, -1 not heard */
    int16_t  setpoint;      /* 1/100 C, 0 = not heard */
    int16_t  min;
    int16_t  max;

    /* internal */
    int64_t  vote_us;       /* the last vote for its kind */
    int16_t  prev_temp;     /* FT: the report before `temp` */
    int64_t  change_us;     /* FT: when `temp` last changed */
    int64_t  asked_us;      /* FT: when the CC last asked for it */
    int16_t  served;        /* RS: the floor temperature it was last served */
    int64_t  served_us;
    uint8_t  btn_ft;        /* RS: the FT its last button press reached */
    uint8_t  btn_votes;
} sniff_node_t;

/* Floor temperatures served to one RS against one FT's reports. */
typedef struct {
    uint8_t  hits;
    uint8_t  misses;
    uint8_t  values;        /* hits on a value other than the hit before */
    int16_t  last;
} sniff_match_t;

typedef struct {
    uint8_t  key[DL_KEY_LEN];
    uint8_t  pass;          /* MACs it verified */
    uint8_t  fail;
    bool     used;
    bool     manual;        /* typed in: never dropped */
} sniff_key_t;

typedef enum {
    SNIFF_KEY_NONE,         /* no key sent since start: re-include a device */
    SNIFF_KEY_CHECKING,     /* one or more candidates, not proven yet */
    SNIFF_KEY_PROVEN,
} sniff_key_state_t;

/* Everything known. Read any field; change them only through the functions.
 * About 30 KB: allocate it, not on the stack. */
typedef struct {
    /* 1. the home ID */
    uint32_t     home;              /* 0 = not known */
    bool         home_manual;
    uint32_t     other_home;        /* a second DEVIlink network, or 0 */
    sniff_home_t homes[SNIFF_HOMES];

    /* 2. the key */
    bool         key_ok;
    uint8_t      key[DL_KEY_LEN];
    int64_t      key_heard_us;      /* the last key frame, 0 = none */
    sniff_key_t  keys[SNIFF_KEYS];

    /* 3-5. the nodes */
    sniff_node_t  nodes[SNIFF_NODES];
    sniff_match_t match[SNIFF_NODES][SNIFF_NODES];  /* [RS][FT], by index */

    int64_t      cc_us;             /* the CC itself last heard (dl_from_cc), 0 = never */

    /* the frames */
    uint32_t     good;              /* our network, checksum good */
    uint32_t     bad;               /* checksum bad, any network */
    uint32_t     repaired;          /* one bit put back, proven by the MAC */
    uint32_t     mac_ok;
    uint32_t     mac_bad;           /* checksum good, MAC bad: corrupt */

    /* internal */
    struct { int64_t t_us; uint32_t hash; } recent[8];
    uint8_t      recent_at;
    struct { uint8_t len; uint8_t data[ZW_FRAME_MAX]; } pdu[SNIFF_PDUS];
    uint8_t      pdu_at;
    dl_pairer_t  pair;
    struct {
        uint8_t  rs;                /* 0 = no press being watched */
        uint8_t  ft;                /* the one FT pushed to so far */
        bool     spoiled;
        int64_t  t_us;
    } press;
} sniff_t;

void sniff_init(sniff_t *s);

/*
 * One received frame, checksum good or not. `t_us` is any clock that only
 * runs forward and is not 0. Returns SNIFF_EV_ bits.
 */
uint32_t sniff_frame(sniff_t *s, const uint8_t *raw, size_t len, int rssi_dbm, int64_t t_us);

/* Call it every second or so: closes what waits for a time to pass. */
uint32_t sniff_tick(sniff_t *s, int64_t now_us);

/* The home ID by hand: settles a conflict, or saves the wait. Everything
 * learned about another network's nodes is dropped. */
void sniff_set_home(sniff_t *s, uint32_t home);

/* A key by hand. It is checked on the next frames like one that was heard,
 * and counts only once SNIFF_EV_KEY has been reported. */
uint32_t sniff_set_key(sniff_t *s, const uint8_t key[DL_KEY_LEN]);

/* What an earlier run found, from flash. */
void sniff_restore(sniff_t *s, uint32_t home, bool home_manual, const uint8_t *proven_key);
void sniff_restore_node(sniff_t *s, uint8_t id, sniff_kind_t kind, uint8_t flag);
void sniff_restore_pair(sniff_t *s, uint8_t rs, uint8_t ft);

sniff_key_state_t sniff_key_state(const sniff_t *s);

/* A node's entry, or NULL. */
const sniff_node_t *sniff_find(const sniff_t *s, uint8_t id);

/* The best floor-temperature match so far for an RS whose partner isn't known
 * yet, or NULL; `m` gets its counts. */
const sniff_node_t *sniff_best_match(const sniff_t *s, uint8_t rs, sniff_match_t *m);

#ifdef __cplusplus
}
#endif
