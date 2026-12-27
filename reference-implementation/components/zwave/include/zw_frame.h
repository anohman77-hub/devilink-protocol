/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * Z-Wave MAC frames (MPDUs) at 9.6/40 kbps: parse and build singlecast, ACK,
 * multicast and routed frames, and mend one that is a single bit off.
 *
 * Plain C, no ESP-IDF calls: tested on a PC by test/host_test.c.
 *
 * Sources: ITU-T G.9959 (01/2015) Annex A.4.2 for the frame format; zwave-js
 * (packages/core, MPDU.ts) for the routed header, which G.9959 leaves out;
 * devilink-protocol-specification.md, section 2, for what was seen on air.
 *
 *   home(4) src fc1 fc2 len dst [routed header] payload checksum
 *
 *   fc1  bit7 routed, bit6 ACK req, bit5 low power, bit4 speed modified,
 *        bits3-0 header type                                   (A.4.2.3)
 *   fc2  bits6-5 beaming info, bits3-0 sequence number         (A.4.2.3.6-7)
 *   len  the whole frame, checksum included                    (A.4.2.4)
 *   checksum  0xFF XOR every preceding byte                    (A.4.2.8)
 *
 * Routed header, between dst (the FINAL destination) and the payload:
 *   flags  bit0 inbound, bit1 routed ACK, bit2 routed error, bit3 extended
 *          header follows; upper nibble = failed hop on an error
 *   hops   upper nibble = repeater count n (1..4), lower nibble = hop index
 *   route  n repeater node ids, always in the original source -> destination
 *          order, also in inbound frames
 *   [ext]  (len << 4 | type), then len bytes
 *
 * The hop index names the route position that RECEIVES this copy. Outbound it
 * runs 0 .. n, n being the final destination; inbound (a routed ACK or error
 * travelling back) it runs n-1 .. 0 and then 0xF for the leg into the original
 * source.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZW_FRAME_MIN        10      /* an ACK: header, dst, checksum */
#define ZW_FRAME_MAX        64      /* aPhyMaxFrameSizeR2, Table A.27 */
#define ZW_CKS_SEED         0xFF    /* A.4.2.8 */

#define ZW_FC1_ROUTED       0x80
#define ZW_FC1_ACK_REQ      0x40
#define ZW_FC1_LOW_POWER    0x20
#define ZW_HTYPE_SINGLECAST 0x01    /* Table A.41 */
#define ZW_HTYPE_MULTICAST  0x02
#define ZW_HTYPE_ACK        0x03

#define ZW_OWN_NODE         1       /* the controller, always */
#define ZW_NODE_MAX         232     /* 0x01..0xE8, Table A.40 */
#define ZW_NODE_BROADCAST   0xFF    /* Table A.44 */

#define ZW_RFLAG_INBOUND    0x01
#define ZW_RFLAG_ACK        0x02
#define ZW_RFLAG_ERROR      0x04
#define ZW_RFLAG_EXT        0x08
#define ZW_HOP_INTO_SRC     0x0F    /* inbound: the leg into the original source */
#define ZW_ROUTE_MAX        4       /* repeaters a route may have */
#define ZW_ROUTE_PARSE_MAX  15      /* what the nibble can claim; parsed, not trusted */

typedef struct {
    uint32_t home;
    uint8_t  src;               /* the originator, also when a repeater sent it */
    uint8_t  dst;               /* the final destination, also when routed */
    uint8_t  fc1;
    uint8_t  fc2;
    /* routed frames whose routing header fits */
    bool     has_route;
    uint8_t  rflags;
    uint8_t  nrep;
    uint8_t  hop;
    uint8_t  route[ZW_ROUTE_PARSE_MAX];
    /* into the frame given to zw_parse_frame */
    const uint8_t *payload;
    size_t   payload_len;
} zw_frame_t;

static inline uint8_t zw_htype(const zw_frame_t *f)  { return f->fc1 & 0x0F; }
static inline uint8_t zw_seq(const zw_frame_t *f)    { return f->fc2 & 0x0F; }
static inline bool    zw_routed(const zw_frame_t *f) { return f->fc1 & ZW_FC1_ROUTED; }

/* 0xFF XOR every byte: the frame's last byte. */
uint8_t zw_checksum(const uint8_t *data, size_t len);

/*
 * Splits a received frame. False when it is shorter than ZW_FRAME_MIN, its
 * length byte disagrees with `len`, or the checksum fails. A routed frame's
 * routing header is taken off the payload when it fits; one that doesn't is
 * left in the payload, has_route false. `payload` points into `raw`, so keep
 * that alive.
 */
bool zw_parse_frame(const uint8_t *raw, size_t len, zw_frame_t *out);

/* True if a multicast frame's address mask includes `node` (A.4.2.6.1). */
bool zw_multicast_includes(const uint8_t *raw, size_t len, uint8_t node);

/*
 * Builders. Each returns the frame length, or 0 if it would not fit `cap` or
 * ZW_FRAME_MAX. `seq` is the 4-bit sequence number (A.4.2.3.7).
 */

/* A direct singlecast; `fc1_flags` is ZW_FC1_ACK_REQ and/or ZW_FC1_LOW_POWER. */
size_t zw_build_singlecast(uint8_t *out, size_t cap, uint32_t home, uint8_t src, uint8_t dst,
                           uint8_t seq, uint8_t fc1_flags, const uint8_t *payload,
                           size_t payload_len);

/* The ACK for a frame: `src` acknowledges `dst`'s frame `seq`. */
size_t zw_build_ack(uint8_t *out, size_t cap, uint32_t home, uint8_t src, uint8_t dst,
                    uint8_t seq);

/* A routed singlecast: data, routed ACK or routed error, as `rflags` says. */
size_t zw_build_routed(uint8_t *out, size_t cap, uint32_t home, uint8_t src, uint8_t dst,
                       uint8_t seq, uint8_t fc1_flags, uint8_t rflags, uint8_t nrep,
                       uint8_t hop, const uint8_t *route, const uint8_t *payload,
                       size_t payload_len);

/*
 * The leg a routed copy is on, by the hop rule above: which node put it on
 * air and which node it is for. False if the hop index is outside the route.
 */
bool zw_route_leg(const zw_frame_t *f, uint8_t *tx, uint8_t *rx);

/*
 * Single-bit repair (cc1101-zwave-phy.md, section 3). A frame that fails its
 * checksum by exactly one bit names that bit's place in its byte (the
 * checksum is a column parity), not the byte: flipping it back in each byte in
 * turn gives one candidate per byte. A candidate fits when it parses, carries
 * `home`, and its payload's own check, if `auth` knows one, passes. The repair
 * is made only when exactly one candidate fits and its flip is in a field that
 * is then known exactly: bytes `auth` covers (for DEVIlink, the MAC) or the
 * fixed header before them (91 00 02), or the home ID or length byte of a
 * frame the MAC proves or of an ACK. Anything else leaves several plausible
 * frames, or one that nothing proves, so the frame stays bad.
 */
typedef enum {
    ZW_AUTH_NONE,       /* not a payload this check knows */
    ZW_AUTH_OK,
    ZW_AUTH_BAD,
} zw_auth_t;

/* `*from`: where in the payload its coverage starts; it runs to the end. The
 * bytes before `from` are a header the check requires exactly (NONE when they
 * differ), so OK proves them too. */
typedef zw_auth_t (*zw_auth_cb_t)(const uint8_t *payload, size_t len, size_t *from);

typedef struct {
    uint8_t     byte;       /* offset of the flipped bit's byte */
    uint8_t     mask;       /* the bit */
    uint8_t     was;        /* the byte as received */
    const char *field;      /* "home ID", "length byte", "MAC-checked", "payload header" */
} zw_repair_t;

/* True if `data` was repaired in place (details in `out`). */
bool zw_repair_frame(uint8_t *data, size_t len, uint32_t home, zw_auth_cb_t auth,
                     zw_repair_t *out);

#ifdef __cplusplus
}
#endif
