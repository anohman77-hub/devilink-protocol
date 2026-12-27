/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
#include "devilink.h"

#include <stdarg.h>
#include <stdio.h>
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

/* ---- XTEA-CBC-MAC, specification section 8.1 ---------------------------- */

static void xtea(uint32_t *v0, uint32_t *v1, const uint32_t k[4])
{
    uint32_t a = *v0, b = *v1, s = 0;
    for (int i = 0; i < 32; i++) {
        a += (((b << 4) ^ (b >> 5)) + b) ^ (s + k[s & 3]);
        s += 0x9E3779B9;
        b += (((a << 4) ^ (a >> 5)) + a) ^ (s + k[(s >> 11) & 3]);
    }
    *v0 = a;
    *v1 = b;
}

void dl_mac(const uint8_t key[DL_KEY_LEN], const uint8_t *body, size_t len,
            uint8_t out[DL_MAC_LEN])
{
    uint32_t k[4];
    for (int i = 0; i < 4; i++) {
        k[i] = be32(key + 4 * i);
    }
    /* 0x80 then zeros to the next 8-byte boundary, but no padding block at all
     * when the body is already aligned, unlike ISO 7816-4. */
    size_t padded = (len + 7) & ~(size_t)7;
    uint32_t v0 = 0, v1 = 0;
    for (size_t i = 0; i < padded; i += 8) {
        uint8_t b[8];
        for (size_t j = 0; j < 8; j++) {
            size_t at = i + j;
            b[j] = at < len ? body[at] : at == len ? 0x80 : 0x00;
        }
        v0 ^= be32(b);
        v1 ^= be32(b + 4);
        xtea(&v0, &v1, k);
    }
    put_be32(out, v1);      /* the second chain word is the MAC */
}

bool dl_key_from_hex(const char *hex, uint8_t key[DL_KEY_LEN])
{
    if (!hex || strlen(hex) != 2 * DL_KEY_LEN) {
        return false;
    }
    for (int i = 0; i < 2 * DL_KEY_LEN; i++) {
        char c = hex[i];
        int v = c >= '0' && c <= '9' ? c - '0' :
                c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) {
            return false;
        }
        key[i / 2] = (uint8_t)(i & 1 ? key[i / 2] << 4 | v : v);
    }
    return true;
}

/* ---- Register map ------------------------------------------------------- */

/* A name only where the meaning is known. */
static const struct {
    uint16_t    id;
    uint8_t     width;
    const char *name;
} s_regs[] = {
    { 0x0300, 2, "room_temp" },
    { 0x0301, 2, "setpoint" },
    { 0x0302, 2, "min_limit" },
    { 0x0303, 2, "max_limit" },
    { 0x0304, 2, "floor_temp" },
    { 0x0305, 2, "setpoint_2" },
    { 0x0306, 2, "min_limit_2" },
    { 0x0307, 2, "max_limit_2" },
    { 0x030F, 1, "battery" },
    { 0x0320, 2, NULL },
    { 0x0321, 2, NULL },
    { 0x0322, 2, NULL },
    { 0x0323, 2, NULL },
    { 0x0324, 2, NULL },
    { 0x0325, 2, "setpoint_step" },
    { 0x0326, 2, NULL },
    { 0x0327, 2, NULL },
    { 0x03F0, 2, "rs_lock" },
    { 0x7001, 1, NULL },
    { 0x7003, 2, "room_off" },
    { 0x7014, 1, NULL },
    { 0x7015, 2, NULL },
    { 0x7016, 2, NULL },
    { 0x7017, 2, NULL },
    { 0x7018, 2, NULL },
    { 0x7019, 2, "ft_feedback" },
    { 0x701B, 1, NULL },
    { 0x701F, 1, "demand" },
    { 0x7020, 2, NULL },
    { 0x7021, 1, NULL },
    { 0x7100, 2, NULL },
    { 0x7105, 1, NULL },
};

int dl_reg_width(uint16_t id)
{
    for (size_t i = 0; i < sizeof(s_regs) / sizeof(s_regs[0]); i++) {
        if (s_regs[i].id == id) {
            return s_regs[i].width;
        }
    }
    return 0;
}

const char *dl_reg_name(uint16_t id)
{
    for (size_t i = 0; i < sizeof(s_regs) / sizeof(s_regs[0]); i++) {
        if (s_regs[i].id == id) {
            return s_regs[i].name;
        }
    }
    return NULL;
}

static uint16_t get_val(const uint8_t *p, int width)
{
    return width == 1 ? p[0] : (uint16_t)(p[0] << 8 | p[1]);
}

static void put_val(uint8_t *p, int width, uint16_t v)
{
    if (width == 1) {
        p[0] = (uint8_t)v;
    } else {
        p[0] = v >> 8;
        p[1] = (uint8_t)v;
    }
}

/* ---- PDU ---------------------------------------------------------------- */

static const uint8_t s_mp_hdr[3] = { 0x91, 0x00, 0x02 };   /* class 0x91, Danfoss */

zw_auth_t dl_auth(const uint8_t key[DL_KEY_LEN], const uint8_t *payload, size_t len,
                  size_t *from)
{
    if (len < sizeof(s_mp_hdr) + 1 + DL_MAC_LEN ||
        memcmp(payload, s_mp_hdr, sizeof(s_mp_hdr)) != 0) {
        return ZW_AUTH_NONE;
    }
    uint8_t mac[DL_MAC_LEN];
    dl_mac(key, payload + sizeof(s_mp_hdr), len - sizeof(s_mp_hdr) - DL_MAC_LEN, mac);
    *from = sizeof(s_mp_hdr);
    return memcmp(mac, payload + len - DL_MAC_LEN, DL_MAC_LEN) ? ZW_AUTH_BAD : ZW_AUTH_OK;
}

dl_err_t dl_parse_pdu(const uint8_t *key, const uint8_t *payload, size_t len, dl_pdu_t *out)
{
    memset(out, 0, sizeof(*out));
    if (len < 4 || memcmp(payload, s_mp_hdr, sizeof(s_mp_hdr)) != 0) {
        return DL_NOT_DEVILINK;
    }
    const uint8_t *d = payload + sizeof(s_mp_hdr);
    size_t dn = len - sizeof(s_mp_hdr);
    out->proto = d[0];
    if (d[0] != DL_PROTO_REG && d[0] != DL_PROTO_REG_RSP50) {
        return DL_OTHER_PROTO;
    }
    /* LEN counts from the sub-protocol byte and excludes the MAC. The reply
     * to a write-only request is the bare header, LEN 5. */
    size_t ln = dn > 1 ? d[1] : 0;
    if (ln < DL_HDR_LEN || dn != ln + DL_MAC_LEN) {
        return DL_BAD_LEN;
    }
    if (key) {
        uint8_t mac[DL_MAC_LEN];
        dl_mac(key, d, ln, mac);
        if (memcmp(mac, d + ln, DL_MAC_LEN) != 0) {
            return DL_BAD_MAC;
        }
    }
    out->seq  = d[2];
    out->type = d[3];
    out->flag = d[4];
    out->data = d + DL_HDR_LEN;
    out->data_len = ln - DL_HDR_LEN;
    if (out->type != DL_TYPE_REQ && out->type != DL_TYPE_RSP) {
        return DL_BAD_TYPE;
    }
    if (!key && (out->seq & 0xF8) != (out->type == DL_TYPE_REQ ? DL_SEQ_REQ : DL_SEQ_RSP)) {
        return DL_BAD_TYPE;
    }
    if (out->type == DL_TYPE_RSP) {
        return DL_OK;
    }

    /* NRW, then the ids (the written ones first), then the written values */
    const uint8_t *p = out->data;
    size_t n = out->data_len;
    if (n == 0) {
        return DL_SHORT;
    }
    out->nread  = p[0] >> 4;
    out->nwrite = p[0] & 0x0F;
    size_t at = 1;
    if (at + 2u * (out->nread + out->nwrite) > n) {
        return DL_SHORT;
    }
    for (int i = 0; i < out->nwrite; i++, at += 2) {
        out->writes[i].id = (uint16_t)(p[at] << 8 | p[at + 1]);
        if (!dl_reg_width(out->writes[i].id)) {
            out->bad_reg = out->writes[i].id;
            return DL_UNKNOWN_REG;
        }
    }
    for (int i = 0; i < out->nread; i++, at += 2) {
        out->reads[i] = (uint16_t)(p[at] << 8 | p[at + 1]);
        if (!key && !dl_reg_width(out->reads[i])) {
            out->bad_reg = out->reads[i];
            return DL_UNKNOWN_REG;
        }
    }
    for (int i = 0; i < out->nwrite; i++) {
        int w = dl_reg_width(out->writes[i].id);
        if (at + w > n) {
            return DL_SHORT;
        }
        out->writes[i].value = get_val(p + at, w);
        at += w;
    }
    if (at < n) {
        out->extra = n - at;
        return DL_EXTRA;
    }
    return DL_OK;
}

const uint8_t *dl_key_exchange(const uint8_t *payload, size_t len)
{
    static const uint8_t hdr[] = { 0x91, 0x00, 0x02, 0x80, 0x04 };
    return len == sizeof(hdr) + DL_KEY_LEN && memcmp(payload, hdr, sizeof(hdr)) == 0
               ? payload + sizeof(hdr) : NULL;
}

bool dl_from_cc(const zw_frame_t *f)
{
    return f->src == ZW_OWN_NODE && !zw_routed(f) && zw_htype(f) == ZW_HTYPE_SINGLECAST &&
           f->payload_len > sizeof(s_mp_hdr) &&
           memcmp(f->payload, s_mp_hdr, sizeof(s_mp_hdr)) == 0;
}

/* Header, MAC and the 91 00 02 wrapper around a body already at out + 3 + 5. */
static size_t finish_pdu(uint8_t *out, const uint8_t key[DL_KEY_LEN], uint8_t proto,
                         uint8_t seq, uint8_t type, uint8_t flag, size_t body_len)
{
    uint8_t *d = out + sizeof(s_mp_hdr);
    memcpy(out, s_mp_hdr, sizeof(s_mp_hdr));
    d[0] = proto;
    d[1] = (uint8_t)body_len;
    d[2] = seq;
    d[3] = type;
    d[4] = flag;
    dl_mac(key, d, body_len, d + body_len);
    return sizeof(s_mp_hdr) + body_len + DL_MAC_LEN;
}

size_t dl_build_request(uint8_t *out, size_t cap, const uint8_t key[DL_KEY_LEN],
                        uint8_t seq, uint8_t flag, const dl_reg_t *writes, int nwrite,
                        const uint16_t *reads, int nread)
{
    if (nwrite < 0 || nwrite > DL_REGS_MAX || nread < 0 || nread > DL_REGS_MAX) {
        return 0;
    }
    size_t body = DL_HDR_LEN + 1 + 2u * (nwrite + nread);
    for (int i = 0; i < nwrite; i++) {
        int w = dl_reg_width(writes[i].id);
        if (!w) {
            return 0;
        }
        body += w;
    }
    if (body > 0xFF || sizeof(s_mp_hdr) + body + DL_MAC_LEN > cap) {
        return 0;
    }
    uint8_t *p = out + sizeof(s_mp_hdr) + DL_HDR_LEN;
    *p++ = (uint8_t)(nread << 4 | nwrite);
    for (int i = 0; i < nwrite; i++, p += 2) {
        put_val(p, 2, writes[i].id);
    }
    for (int i = 0; i < nread; i++, p += 2) {
        put_val(p, 2, reads[i]);
    }
    for (int i = 0; i < nwrite; i++) {
        int w = dl_reg_width(writes[i].id);
        put_val(p, w, writes[i].value);
        p += w;
    }
    return finish_pdu(out, key, DL_PROTO_REG, seq, DL_TYPE_REQ, flag, body);
}

size_t dl_build_response(uint8_t *out, size_t cap, const uint8_t key[DL_KEY_LEN],
                         uint8_t proto, uint8_t seq, uint8_t flag,
                         const dl_reg_t *values, int n)
{
    if (n < 0 || n > DL_REGS_MAX) {
        return 0;
    }
    size_t body = DL_HDR_LEN;
    for (int i = 0; i < n; i++) {
        int w = dl_reg_width(values[i].id);
        if (!w) {
            return 0;
        }
        body += w;
    }
    if (body > 0xFF || sizeof(s_mp_hdr) + body + DL_MAC_LEN > cap) {
        return 0;
    }
    uint8_t *p = out + sizeof(s_mp_hdr) + DL_HDR_LEN;
    for (int i = 0; i < n; i++) {
        int w = dl_reg_width(values[i].id);
        put_val(p, w, values[i].value);
        p += w;
    }
    return finish_pdu(out, key, proto, seq, DL_TYPE_RSP, flag, body);
}

/* ---- Pairing ------------------------------------------------------------ */

static int find(const dl_pairer_t *p, uint8_t requester, uint8_t responder, uint8_t seq3)
{
    for (int i = 0; i < DL_PAIR_SLOTS; i++) {
        if (p->slot[i].age && p->slot[i].requester == requester &&
            p->slot[i].responder == responder && p->slot[i].seq3 == seq3) {
            return i;
        }
    }
    return -1;
}

void dl_pair_request(dl_pairer_t *p, uint8_t src, uint8_t dst, const dl_pdu_t *req)
{
    /* A repeat of a pending request replaces it; otherwise a free slot, or
     * the oldest when the table is full. */
    int use = find(p, src, dst, req->seq & 7);
    if (use < 0) {
        use = 0;
        for (int i = 0; i < DL_PAIR_SLOTS; i++) {
            if (!p->slot[i].age) {
                use = i;
                break;
            }
            if (p->slot[i].age < p->slot[use].age) {
                use = i;
            }
        }
    }
    p->slot[use].age = ++p->age;
    p->slot[use].requester = src;
    p->slot[use].responder = dst;
    p->slot[use].seq3 = req->seq & 7;
    p->slot[use].nread = req->nread;
    memcpy(p->slot[use].reads, req->reads, sizeof(req->reads[0]) * req->nread);
}

int dl_pair_response(dl_pairer_t *p, uint8_t src, uint8_t dst, const dl_pdu_t *rsp,
                     dl_reg_t out[DL_REGS_MAX])
{
    int s = find(p, dst, src, rsp->seq & 7);
    if (s < 0) {
        return -1;
    }
    p->slot[s].age = 0;     /* consumed either way */
    if (rsp->flag == DL_FLAG_REFUSED) {
        return -1;
    }

    /* The width check catches a response matched to the wrong request:
     * without it, a floor temperature of 0.00 C. */
    size_t need = 0;
    for (int i = 0; i < p->slot[s].nread; i++) {
        int w = dl_reg_width(p->slot[s].reads[i]);
        if (!w) {
            return -1;
        }
        need += w;
    }
    if (need != rsp->data_len) {
        return -1;
    }
    const uint8_t *d = rsp->data;
    for (int i = 0; i < p->slot[s].nread; i++) {
        int w = dl_reg_width(p->slot[s].reads[i]);
        out[i].id = p->slot[s].reads[i];
        out[i].value = get_val(d, w);
        d += w;
    }
    return p->slot[s].nread;
}

/* ---- One-line decode ---------------------------------------------------- */

typedef struct {
    char  *buf;
    size_t cap;
    size_t n;
} line_t;

static void put(line_t *l, const char *fmt, ...)
{
    if (l->n + 1 >= l->cap) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(l->buf + l->n, l->cap - l->n, fmt, ap);
    va_end(ap);
    if (r > 0) {
        l->n += (size_t)r < l->cap - l->n ? (size_t)r : l->cap - l->n - 1;
    }
}

static void put_regs(line_t *l, const dl_reg_t *r, int n)
{
    for (int i = 0; i < n; i++) {
        put(l, " %04x=%0*x", r[i].id, 2 * dl_reg_width(r[i].id), r[i].value);
    }
}

size_t dl_describe(char *buf, size_t cap, const uint8_t *key, dl_pairer_t *p,
                   const uint8_t *raw, size_t len)
{
    line_t l = { buf, cap, 0 };
    if (cap) {
        buf[0] = '\0';
    }
    zw_frame_t f;
    if (!zw_parse_frame(raw, len, &f)) {
        put(&l, "cks bad");
        return l.n;
    }
    put(&l, "%u->%u", f.src, f.dst);
    if (f.has_route) {
        put(&l, " via ");
        for (int i = 0; i < f.nrep; i++) {
            put(&l, i ? ",%u" : "%u", f.route[i]);
        }
        put(&l, " hop %X", f.hop);
        if (f.rflags & ZW_RFLAG_ERROR) {
            put(&l, " routed error, failed hop %u", f.rflags >> 4);
            return l.n;
        }
        if (f.rflags & ZW_RFLAG_ACK) {
            put(&l, " routed ack");
            return l.n;
        }
    }
    if (!zw_routed(&f) && zw_htype(&f) == ZW_HTYPE_ACK) {
        put(&l, " ack");
        return l.n;
    }
    if (!f.payload_len) {
        put(&l, " empty");
        return l.n;
    }

    dl_pdu_t pdu;
    dl_err_t err = dl_parse_pdu(key, f.payload, f.payload_len, &pdu);
    if (err == DL_NOT_DEVILINK) {
        put(&l, " cc %02x", f.payload[0]);      /* some other command class */
        return l.n;
    }
    if (err == DL_OTHER_PROTO) {
        put(&l, dl_key_exchange(f.payload, f.payload_len) ? " network key" : " dl %02x",
            pdu.proto);
        return l.n;
    }
    if (pdu.proto == DL_PROTO_REG_RSP50) {
        put(&l, " p50");
    }
    switch (err) {
    case DL_BAD_LEN:
        put(&l, " len bad");
        return l.n;
    case DL_BAD_MAC:
        put(&l, " mac bad");
        return l.n;
    case DL_BAD_TYPE:
        put(&l, " type %02x", pdu.type);
        return l.n;
    default:
        break;
    }

    if (pdu.type == DL_TYPE_REQ) {
        put(&l, " req %02x flag %02x", pdu.seq, pdu.flag);
        switch (err) {
        case DL_SHORT:
            put(&l, " short");
            return l.n;
        case DL_UNKNOWN_REG:
            put(&l, " reg %04x?", pdu.bad_reg);
            return l.n;
        case DL_EXTRA:
            put(&l, " +%u", (unsigned)pdu.extra);
            return l.n;
        default:
            break;
        }
        if (pdu.nwrite) {
            put(&l, " w");
            put_regs(&l, pdu.writes, pdu.nwrite);
        }
        if (pdu.nread) {
            put(&l, " r");
            for (int i = 0; i < pdu.nread; i++) {
                put(&l, " %04x", pdu.reads[i]);
            }
        }
        dl_pair_request(p, f.src, f.dst, &pdu);
        return l.n;
    }

    put(&l, " rsp %02x flag %02x", pdu.seq, pdu.flag);
    dl_reg_t vals[DL_REGS_MAX];
    int n = dl_pair_response(p, f.src, f.dst, &pdu, vals);
    if (n < 0) {
        put(&l, pdu.flag == DL_FLAG_REFUSED ? " refused" : " unpaired %uB",
            (unsigned)pdu.data_len);
    } else if (n == 0) {
        put(&l, " done");
    } else {
        put_regs(&l, vals, n);
    }
    return l.n;
}
