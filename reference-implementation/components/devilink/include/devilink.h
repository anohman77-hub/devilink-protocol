/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * DEVIlink application layer: the register PDU carried in command class 0x91
 * (manufacturer 0x0002), its XTEA-CBC-MAC, the register map, and pairing
 * responses with their requests. The Z-Wave frame around it is zw_frame.h.
 *
 * Plain C, no ESP-IDF calls: tested on a PC by test/host_test.c.
 *
 * See devilink-protocol-specification.md: section 4 for the PDU, 7 for the
 * registers, 8 for the MAC and the key.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "zw_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- PDU: 91 00 02 | 10 LEN SEQ TYPE FLAG NRW ids.. values.. | MAC(4) -- */

#define DL_KEY_LEN          16
#define DL_MAC_LEN          4
#define DL_PROTO_REG        0x10    /* register read/write, both directions */
#define DL_PROTO_REG_RSP50  0x50    /* the CC's register response to an RS */
#define DL_TYPE_REQ         0x0C
#define DL_TYPE_RSP         0x0D
#define DL_SEQ_REQ          0x10    /* requests run 0x10..0x17, responses 0x08..0x0F, */
#define DL_SEQ_RSP          0x08    /* and the low 3 bits pair the two */
#define DL_FLAG_REFUSED     0x01    /* in a response: the CC doesn't know the requester */
#define DL_REGS_MAX         15      /* read and write counts are nibbles */
#define DL_HDR_LEN          5       /* 10 LEN SEQ TYPE FLAG */

typedef struct {
    uint16_t id;
    uint16_t value;         /* every known register is 1 or 2 bytes */
} dl_reg_t;

typedef enum {
    DL_OK = 0,
    DL_NOT_DEVILINK,        /* payload is not 91 00 02 .. */
    DL_OTHER_PROTO,         /* another sub-protocol (0x80 security, ..): `proto` says which */
    DL_BAD_LEN,             /* LEN disagrees with the payload */
    DL_BAD_MAC,             /* corrupt: the 8-bit checksum is not enough */
    DL_BAD_TYPE,            /* neither request nor response */
    DL_SHORT,               /* ids or values run past LEN */
    DL_EXTRA,               /* bytes left over after the values: `extra` */
    DL_UNKNOWN_REG,         /* a register of unknown width: `bad_reg` */
} dl_err_t;

typedef struct {
    uint8_t  proto;
    uint8_t  seq;           /* 0x10..0x17 requests, 0x08..0x0F responses */
    uint8_t  type;
    uint8_t  flag;          /* requests: the requester's own id, 0 for the CC;
                               responses: 0, or 1 for a refusal */
    /* requests */
    uint8_t  nwrite;
    uint8_t  nread;
    dl_reg_t writes[DL_REGS_MAX];
    uint16_t reads[DL_REGS_MAX];
    /* responses: values only, meaningless until paired */
    const uint8_t *data;
    size_t   data_len;
    /* diagnostics */
    uint16_t bad_reg;
    size_t   extra;
} dl_pdu_t;

/*
 * Parses and MAC-checks an application payload. Nothing decoded from a frame
 * is trustworthy unless this returns DL_OK.
 *
 * With `key` NULL the MAC is not checked, for a sniffer that doesn't know the
 * key yet. The structure then has to carry the weight, so it is checked harder:
 * every register id must be known, reads included, and SEQ must be in the band
 * for its type. A corrupt value still gets through now and then (about 1 in
 * 256 corrupt frames passes the checksum): don't act on a single frame.
 */
dl_err_t dl_parse_pdu(const uint8_t *key, const uint8_t *payload, size_t len, dl_pdu_t *out);

/* XTEA-CBC-MAC over the PDU body (from the 0x10 byte, MAC excluded). */
void dl_mac(const uint8_t key[DL_KEY_LEN], const uint8_t *body, size_t len,
            uint8_t out[DL_MAC_LEN]);

/* The link layer's single-bit repair check (zw_repair_frame): ZW_AUTH_NONE
 * for a payload that isn't 91 00 02 with room for a MAC, else whether the
 * MAC holds. It covers from the 0x10 byte (`*from` = 3) to the payload's end,
 * MAC included; the 91 00 02 before it must be exact, so a bit flipped
 * there is mended too when the MAC then holds. */
zw_auth_t dl_auth(const uint8_t key[DL_KEY_LEN], const uint8_t *payload, size_t len,
                  size_t *from);

/*
 * A request payload, 91 00 02 through the MAC: writes first, then reads.
 * FLAG is the requester's own id, 0x00 for the CC. Returns its length, or 0
 * if a written register's width is unknown or it would not fit.
 */
size_t dl_build_request(uint8_t *out, size_t cap, const uint8_t key[DL_KEY_LEN],
                        uint8_t seq, uint8_t flag, const dl_reg_t *writes, int nwrite,
                        const uint16_t *reads, int nread);

/*
 * A response payload carrying `values` in order (the registers that were
 * read; none for a write-only request). `proto` is DL_PROTO_REG, or
 * DL_PROTO_REG_RSP50 for the CC's answer to an RS. Returns its length or 0.
 */
size_t dl_build_response(uint8_t *out, size_t cap, const uint8_t key[DL_KEY_LEN],
                         uint8_t proto, uint8_t seq, uint8_t flag,
                         const dl_reg_t *values, int n);

/* Parses 32 hex digits. False on anything else. */
bool dl_key_from_hex(const char *hex, uint8_t key[DL_KEY_LEN]);

/* ---- Key distribution, sub-protocol 0x80 (specification section 8.4) ---- */

/*
 * The one frame that carries the network key, sent by the CC in clear to a
 * device it has just included:  91 00 02 80 04 <16-byte key>. Returns a
 * pointer to the key inside `payload`, or NULL if it isn't that frame. It has
 * no MAC: prove the key on other frames before using it.
 */
const uint8_t *dl_key_exchange(const uint8_t *payload, size_t len);

/*
 * True for a frame that only the CC itself can have put on air: unrouted, from
 * node 1, with a DEVIlink payload. A routed frame from node 1 may be a
 * repeater's copy, and an ACK or an empty one can be protocol-level traffic
 * (specification section 2.6).
 */
bool dl_from_cc(const zw_frame_t *f);

/* ---- Register map (specification section 7) ----------------------------- */

#define DL_REG_ROOM_TEMP    0x0300  /* RS's measured air temperature, 1/100 C */
#define DL_REG_SETPOINT     0x0301
#define DL_REG_MIN_LIMIT    0x0302
#define DL_REG_MAX_LIMIT    0x0303
#define DL_REG_FLOOR_TEMP   0x0304  /* FT's measured floor temperature */
#define DL_REG_BATTERY      0x030F
#define DL_REG_RS_LOCK      0x03F0  /* 0 none, 1 RS disabled, 2 manual hold */
#define DL_REG_ROOM_OFF     0x7003  /* 0x0100 heat off, 0x0000 on */
#define DL_ROOM_OFF         0x0100
#define DL_REG_FT_FEEDBACK  0x7019
#define DL_REG_DEMAND       0x701F  /* 0..255, the CC's control output */
#define DL_REG_PUSH         0x7021  /* written in out-of-band pushes and the boot walk */

/* Each unit's range, 7.00-35.00 C: a temperature outside it is a sentinel,
 * not a measurement, even in a frame whose MAC holds. */
#define DL_TEMP_MIN         700
#define DL_TEMP_MAX         3500
static inline bool dl_temp_ok(int v) { return v >= DL_TEMP_MIN && v <= DL_TEMP_MAX; }

/* Value width in bytes, 0 if unknown. */
int dl_reg_width(uint16_t id);

/* Short name for logs, NULL if the register's meaning is unknown. */
const char *dl_reg_name(uint16_t id);

/* ---- Pairing a response to its request ---------------------------------- */

#define DL_PAIR_SLOTS       32

/*
 * Requests waiting for their response, keyed on (requester, responder, low
 * 3 bits of SEQ). Zero-initialise before use. A full table evicts its oldest
 * entry. Not thread-safe: one owner.
 */
typedef struct {
    struct {
        uint32_t age;       /* 0 = free */
        uint8_t  requester;
        uint8_t  responder;
        uint8_t  seq3;
        uint8_t  nread;
        uint16_t reads[DL_REGS_MAX];
    } slot[DL_PAIR_SLOTS];
    uint32_t age;
} dl_pairer_t;

/* Records a request from `src` to `dst`. */
void dl_pair_request(dl_pairer_t *p, uint8_t src, uint8_t dst, const dl_pdu_t *req);

/*
 * Matches a response from `src` to `dst` with its request and
 * decodes its values into `out`. Returns how many (0 for the reply to a
 * write-only request), or -1 if no request is pending for it or the widths
 * disagree: then the response belongs to a request that was not heard, and
 * its bytes must not be guessed at. A refusal (FLAG 0x01) also gives -1.
 */
int dl_pair_response(dl_pairer_t *p, uint8_t src, uint8_t dst, const dl_pdu_t *rsp,
                     dl_reg_t out[DL_REGS_MAX]);

/* ---- One-line decode for logs ------------------------------------------- */

/*
 * Decodes a received frame into one line, e.g.
 *   "1->2 req 15 flag 00 w 701f=5a r 0304"
 *   "2->1 via 4 hop F rsp 0d flag 00 0304=08f8"
 * and feeds the pairer. `key` may be NULL (dl_parse_pdu). Returns strlen of the
 * line (truncated to fit `cap`).
 */
size_t dl_describe(char *buf, size_t cap, const uint8_t *key, dl_pairer_t *p,
                   const uint8_t *raw, size_t len);

#ifdef __cplusplus
}
#endif
