/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
#include "zw_frame.h"

#include <string.h>

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}

uint8_t zw_checksum(const uint8_t *data, size_t len)
{
    uint8_t c = ZW_CKS_SEED;
    for (size_t i = 0; i < len; i++) {
        c ^= data[i];
    }
    return c;
}

bool zw_parse_frame(const uint8_t *raw, size_t len, zw_frame_t *out)
{
    if (len < ZW_FRAME_MIN || len > ZW_FRAME_MAX || raw[7] != len ||
        zw_checksum(raw, len - 1) != raw[len - 1]) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->home = be32(raw);
    out->src  = raw[4];
    out->fc1  = raw[5];
    out->fc2  = raw[6];
    out->dst  = raw[8];

    const uint8_t *body = raw + 9;
    size_t n = len - 10;
    if ((out->fc1 & ZW_FC1_ROUTED) && n >= 2) {
        uint8_t nrep = body[1] >> 4;
        size_t hdr = 2u + nrep;
        /* zwave-js: an extended header, (len << 4 | type) then len bytes */
        if ((body[0] & ZW_RFLAG_EXT) && hdr < n) {
            hdr += 1u + (body[hdr] >> 4);
        }
        if (hdr <= n) {
            out->has_route = true;
            out->rflags = body[0];
            out->nrep = nrep;
            out->hop = body[1] & 0x0F;
            memcpy(out->route, body + 2, nrep);
            body += hdr;
            n -= hdr;
        }
    }
    out->payload = body;
    out->payload_len = n;
    return true;
}

bool zw_multicast_includes(const uint8_t *raw, size_t len, uint8_t node)
{
    /* A.4.2.6.1: control byte (address offset << 5 | mask bytes), then the
     * mask, bit 0 of byte 0 being node offset + 1 */
    if (len < ZW_FRAME_MIN || (raw[5] & 0x0F) != ZW_HTYPE_MULTICAST || node == 0) {
        return false;
    }
    unsigned offset = (raw[8] >> 5) * 32u;
    unsigned nmask = raw[8] & 0x1F;
    if (node <= offset || 9u + nmask > len - 1) {
        return false;
    }
    unsigned bit = node - offset - 1;
    return bit / 8 < nmask && (raw[9 + bit / 8] >> (bit % 8) & 1);
}

static size_t finish(uint8_t *out, size_t len)
{
    out[7] = (uint8_t)len;
    out[len - 1] = zw_checksum(out, len - 1);
    return len;
}

static void header(uint8_t *out, uint32_t home, uint8_t src, uint8_t fc1, uint8_t seq,
                   uint8_t dst)
{
    put_be32(out, home);
    out[4] = src;
    out[5] = fc1;
    out[6] = seq & 0x0F;
    out[8] = dst;
}

size_t zw_build_singlecast(uint8_t *out, size_t cap, uint32_t home, uint8_t src, uint8_t dst,
                           uint8_t seq, uint8_t fc1_flags, const uint8_t *payload,
                           size_t payload_len)
{
    size_t len = ZW_FRAME_MIN + payload_len;
    if (len > cap || len > ZW_FRAME_MAX) {
        return 0;
    }
    header(out, home, src, ZW_HTYPE_SINGLECAST | (fc1_flags & (ZW_FC1_ACK_REQ | ZW_FC1_LOW_POWER)),
           seq, dst);
    memcpy(out + 9, payload, payload_len);
    return finish(out, len);
}

size_t zw_build_ack(uint8_t *out, size_t cap, uint32_t home, uint8_t src, uint8_t dst,
                    uint8_t seq)
{
    if (cap < ZW_FRAME_MIN) {
        return 0;
    }
    header(out, home, src, ZW_HTYPE_ACK, seq, dst);
    return finish(out, ZW_FRAME_MIN);
}

size_t zw_build_routed(uint8_t *out, size_t cap, uint32_t home, uint8_t src, uint8_t dst,
                       uint8_t seq, uint8_t fc1_flags, uint8_t rflags, uint8_t nrep,
                       uint8_t hop, const uint8_t *route, const uint8_t *payload,
                       size_t payload_len)
{
    size_t len = ZW_FRAME_MIN + 2u + nrep + payload_len;
    if (nrep > ZW_ROUTE_PARSE_MAX || (rflags & ZW_RFLAG_EXT) || len > cap ||
        len > ZW_FRAME_MAX) {
        return 0;
    }
    header(out, home, src,
           ZW_FC1_ROUTED | ZW_HTYPE_SINGLECAST | (fc1_flags & (ZW_FC1_ACK_REQ | ZW_FC1_LOW_POWER)),
           seq, dst);
    out[9] = rflags;
    out[10] = (uint8_t)(nrep << 4 | (hop & 0x0F));
    memcpy(out + 11, route, nrep);
    memcpy(out + 11 + nrep, payload, payload_len);
    return finish(out, len);
}

bool zw_route_leg(const zw_frame_t *f, uint8_t *tx, uint8_t *rx)
{
    if (!f->has_route || f->nrep == 0) {
        return false;
    }
    int n = f->nrep;
    if (f->rflags & ZW_RFLAG_INBOUND) {
        int h = f->hop == ZW_HOP_INTO_SRC ? -1 : f->hop;
        if (h >= n) {
            return false;
        }
        *tx = h == n - 1 ? f->src : f->route[h + 1];
        *rx = h == -1 ? f->dst : f->route[h];
    } else {
        int h = f->hop;
        if (h > n) {
            return false;
        }
        *tx = h == 0 ? f->src : f->route[h - 1];
        *rx = h == n ? f->dst : f->route[h];
    }
    return true;
}

bool zw_repair_frame(uint8_t *data, size_t len, uint32_t home, zw_auth_cb_t auth,
                     zw_repair_t *out)
{
    if (len < ZW_FRAME_MIN || len > ZW_FRAME_MAX) {
        return false;
    }
    uint8_t syn = zw_checksum(data, len - 1) ^ data[len - 1];
    if (!syn || (syn & (syn - 1))) {
        return false;           /* good, or more than one bit wrong */
    }
    /* Every candidate first: a frame is DEVIlink if any candidate keeps its
     * 91 00 02 header, and then only candidates that pass its MAC fit; one
     * that breaks the header (a flip in it) isn't another way to read it. */
    uint8_t c[ZW_FRAME_MAX];
    zw_auth_t auth_of[ZW_FRAME_MAX];
    const char *field_of[ZW_FRAME_MAX];
    bool parsed[ZW_FRAME_MAX];
    bool authed = false;
    for (size_t i = 0; i < len; i++) {
        memcpy(c, data, len);
        c[i] ^= syn;
        zw_frame_t f;
        parsed[i] = zw_parse_frame(c, len, &f) && f.home == home;
        if (!parsed[i]) {
            continue;
        }
        size_t from = 0;
        auth_of[i] = auth ? auth(f.payload, f.payload_len, &from) : ZW_AUTH_NONE;
        authed |= auth_of[i] != ZW_AUTH_NONE;
        size_t pay = (size_t)(f.payload - c);
        /* The home ID and length byte are fixed exactly, but only in a frame
         * that is what it seems: one its MAC proves, or an ACK (no payload).
         * Several errors can pass for one, and make a DEVIlink frame look
         * like a plain one that is a home ID bit off. */
        bool sure = auth_of[i] == ZW_AUTH_OK || f.payload_len == 0;
        if (i < 4 && sure) {
            field_of[i] = "home ID";
        } else if (i == 7 && sure) {
            field_of[i] = "length byte";
        } else if (auth_of[i] == ZW_AUTH_OK && i >= pay + from && i < pay + f.payload_len) {
            field_of[i] = "MAC-checked";
        } else if (auth_of[i] == ZW_AUTH_OK && i >= pay && i < pay + from) {
            /* The header before the MAC's coverage (DEVIlink's 91 00 02) is
             * a constant the check requires exactly: put back, with the MAC
             * passing, it is as sure as a MAC-covered byte. */
            field_of[i] = "payload header";
        } else {
            field_of[i] = NULL;     /* fits, but nothing proves it */
        }
    }
    int fits = 0;
    size_t at = 0;
    const char *field = NULL;
    for (size_t i = 0; i < len; i++) {
        if (parsed[i] && (authed ? auth_of[i] == ZW_AUTH_OK : true)) {
            fits++;
            at = i;
            field = field_of[i];
        }
    }
    if (fits != 1 || !field) {
        return false;
    }
    out->byte  = (uint8_t)at;
    out->mask  = syn;
    out->was   = data[at];
    out->field = field;
    data[at] ^= syn;
    return true;
}
