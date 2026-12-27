/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * Routes from node 1 to every node, learned from traffic and kept in NVS, and
 * a search for new ones when those fail.
 *
 * What is learned, from every frame heard:
 *   - a direct frame between node 1 and X: X is in direct range
 *   - routed data from node 1 to X: that route to X
 *   - routed data from X to node 1: the reverse of its route
 *   - a routed ACK from X to node 1: the route worked; a routed error: it
 *     failed (the list is in node 1 -> X order in both, zw_frame.h)
 *   - a MAC ACK from X to node 1: direct worked
 *
 * And, for the search, a graph of links proven between any two nodes:
 *   - a MAC ACK from X to Y: X and Y hear each other
 *   - a repeater putting a routed copy on air: it heard the copy before it,
 *     from the node before it on the route, and it is a repeater
 *   - a routed ACK leaving the final destination: it heard the data from the
 *     route's last repeater
 * A frame only heard proves nothing about its receiver, so it isn't a link.
 *
 * Only once the controller has declared its devices (zw_set_listening,
 * zw_set_member): a frame naming any other node is corrupt, not news. The
 * checksum is an XOR of the bytes, so two flips in the same bit of two bytes
 * cancel, and such frames name repeaters that don't exist.
 *
 * No explorer frames: this network never uses them. The original CC finds a
 * route by trying FTs as repeaters itself, and zw_route_search_paths() does
 * the same, over the graph.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "zw_internal.h"

static const char *TAG = "zw_route";

typedef struct {
    zw_path_t path;
    bool      used;
    uint16_t  ok;
    uint16_t  fail;
    uint32_t  last_ok_s;        /* uptime seconds of the last success, 0 never */
    uint32_t  last_seen_s;
} slot_t;

typedef uint8_t mask_t[ZW_MASK_BYTES];

static slot_t (*s_table)[ZW_PATHS_PER_NODE];    /* [node][slot] */
static mask_t *s_links;                         /* [node] its proven neighbours */
static mask_t  s_reps;                          /* seen repeating */
static mask_t  s_listen;                        /* declared FTs (zw_set_listening) */
static mask_t  s_member;                        /* declared RSs (zw_set_member) */
static bool    s_unsaved;                       /* since the last zw_route_persist() */
static bool    s_links_unsaved;
static bool    s_save_soon;                     /* a forget: don't wait out the throttle */

static uint32_t now_s(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000000) + 1;   /* never 0 */
}

static bool bit(const uint8_t *m, int n)
{
    return m[n >> 3] & (1u << (n & 7));
}

static void set_bit(uint8_t *m, int n, bool on)
{
    if (on) {
        m[n >> 3] |= 1u << (n & 7);
    } else {
        m[n >> 3] &= ~(1u << (n & 7));
    }
}

static bool node_ok(uint8_t n)
{
    return n >= 1 && n <= ZW_NODE_MAX;
}

/* Whether the controller has declared its devices: until then every node is
 * taken as it comes. */
static bool declared(void)
{
    for (size_t i = 0; i < sizeof(s_listen); i++) {
        if (s_listen[i]) {
            return true;
        }
    }
    return false;
}

/* One of ours: node 1, or a declared FT or RS. */
static bool member(uint8_t n)
{
    return node_ok(n) &&
           (n == ZW_OWN_NODE || !declared() || bit(s_listen, n) || bit(s_member, n));
}

/* Each repeater a declared FT (with nothing declared, any node). */
static bool path_ok(const zw_path_t *p)
{
    for (int i = 0; i < p->nrep && declared(); i++) {
        if (!node_ok(p->rep[i]) || !bit(s_listen, p->rep[i])) {
            return false;
        }
    }
    return true;
}

esp_err_t zw_route_init(void)
{
    if (s_table) {
        return ESP_OK;
    }
    s_table = calloc(ZW_NODE_MAX + 1, sizeof(*s_table));     /* ~23 KB */
    s_links = calloc(ZW_NODE_MAX + 1, sizeof(*s_links));     /* ~7 KB */
    if (!s_table || !s_links) {
        free(s_table);
        free(s_links);
        s_table = NULL;
        s_links = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static bool same(const zw_path_t *a, const zw_path_t *b)
{
    return a->nrep == b->nrep && memcmp(a->rep, b->rep, a->nrep) == 0;
}

/* Worth keeping: recently successful first, then fewest failures. */
static int64_t score(const slot_t *s)
{
    return (int64_t)s->last_ok_s * 1000 - s->fail * 10 + (s->ok > 0) * 1000000000LL;
}

static bool slot_ok(uint8_t node, const zw_path_t *p)
{
    return s_table && node_ok(node) && node != ZW_OWN_NODE && p->nrep <= ZW_ROUTE_MAX;
}

static slot_t *find(uint8_t node, const zw_path_t *p)
{
    if (!slot_ok(node, p)) {
        return NULL;
    }
    for (int i = 0; i < ZW_PATHS_PER_NODE; i++) {
        if (s_table[node][i].used && same(&s_table[node][i].path, p)) {
            return &s_table[node][i];
        }
    }
    return NULL;
}

static slot_t *find_or_add(uint8_t node, const zw_path_t *p)
{
    slot_t *s = find(node, p);
    if (s || !slot_ok(node, p)) {
        return s;
    }
    slot_t *slots = s_table[node];
    slot_t *worst = &slots[0];
    for (int i = 0; i < ZW_PATHS_PER_NODE; i++) {
        if (!slots[i].used) {
            worst = &slots[i];
            break;
        }
        if (score(&slots[i]) < score(worst)) {
            worst = &slots[i];
        }
    }
    memset(worst, 0, sizeof(*worst));
    worst->path = *p;
    worst->used = true;
    s_unsaved = true;
    return worst;
}

static void seen(uint8_t node, const zw_path_t *p)
{
    slot_t *s = find_or_add(node, p);
    if (s) {
        s->last_seen_s = now_s();
    }
}

void zw_route_result(uint8_t node, const zw_path_t *p, bool ok)
{
    slot_t *s = ok ? find_or_add(node, p) : find(node, p);
    if (!s) {
        return;
    }
    if (ok) {
        s->ok++;
        s->last_ok_s = now_s();
    } else {
        s->fail++;
    }
    s->last_seen_s = now_s();
    s_unsaved = true;
}

static void path_from(const zw_frame_t *f, bool reverse, zw_path_t *p)
{
    p->nrep = f->nrep;
    for (int i = 0; i < f->nrep; i++) {
        p->rep[i] = reverse ? f->route[f->nrep - 1 - i] : f->route[i];
    }
}

/* ---- link graph ---- */

static void add_link(uint8_t a, uint8_t b)
{
    if (!s_links || !member(a) || !member(b) || a == b || bit(s_links[a], b)) {
        return;
    }
    set_bit(s_links[a], b, true);
    set_bit(s_links[b], a, true);
    s_links_unsaved = true;
}

static void repeater(uint8_t n)
{
    if (node_ok(n) && n != ZW_OWN_NODE && !bit(s_reps, n)) {
        set_bit(s_reps, n, true);
        s_links_unsaved = true;
    }
}

/* What a routed copy proves (top of file). The copies travel src, the
 * repeaters (in reverse when inbound), dst; the hop index says which one
 * this is (zw_frame.h). */
static void observe_links(const zw_frame_t *f)
{
    int n = f->nrep;
    bool in = f->rflags & ZW_RFLAG_INBOUND;
    uint8_t seq[ZW_ROUTE_MAX + 2];
    seq[0] = f->src;
    for (int i = 0; i < n; i++) {
        seq[1 + i] = in ? f->route[n - 1 - i] : f->route[i];
    }
    seq[n + 1] = f->dst;
    /* the position of the node that put this copy on air */
    int at = !in ? f->hop : f->hop == ZW_HOP_INTO_SRC ? n : n - 1 - f->hop;
    if (at < 0 || at > n) {
        return;
    }
    if (at > 0) {
        add_link(seq[at - 1], seq[at]);
        repeater(seq[at]);
    } else if (in && (f->rflags & (ZW_RFLAG_ACK | ZW_RFLAG_ERROR)) == ZW_RFLAG_ACK) {
        add_link(seq[0], seq[1]);       /* the destination answering what seq[1] brought it */
    }
}

bool zw_linked(uint8_t a, uint8_t b)
{
    return s_links && member(a) && member(b) && bit(s_links[a], b);
}

bool zw_is_repeater(uint8_t node)
{
    if (!node_ok(node) || node == ZW_OWN_NODE) {
        return false;
    }
    return bit(s_listen, node) || (!declared() && bit(s_reps, node));
}

void zw_listening_mask(uint8_t *mask, size_t len)
{
    memset(mask, 0, len);
    for (int n = 1; n <= ZW_NODE_MAX && (size_t)(n - 1) < len * 8; n++) {
        if (n == ZW_OWN_NODE || zw_is_repeater(n)) {
            mask[(n - 1) >> 3] |= 1u << ((n - 1) & 7);
        }
    }
}

void zw_route_add_neighbours(uint8_t node, const uint8_t *mask, size_t len)
{
    for (size_t i = 0; i < len * 8; i++) {
        if (mask[i >> 3] & (1u << (i & 7))) {
            add_link(node, (uint8_t)(i + 1));
        }
    }
}

void zw_set_listening(uint8_t node, bool on)
{
    if (node_ok(node) && node != ZW_OWN_NODE) {
        set_bit(s_listen, node, on);
    }
}

void zw_set_member(uint8_t node, bool on)
{
    if (node_ok(node) && node != ZW_OWN_NODE) {
        set_bit(s_member, node, on);
    }
}

/* A frame naming only declared nodes, with declared FTs as its repeaters
 * (top of file). A broadcast's destination names no node. */
static bool frame_ours(const zw_frame_t *f)
{
    if (!member(f->src) || (f->dst != ZW_NODE_BROADCAST && !member(f->dst))) {
        return false;
    }
    if (declared() && zw_routed(f) && f->has_route) {
        for (int i = 0; i < f->nrep && i < ZW_ROUTE_MAX; i++) {
            if (!node_ok(f->route[i]) || !bit(s_listen, f->route[i])) {
                return false;
            }
        }
    }
    return true;
}

void zw_route_observe(const zw_frame_t *f)
{
    zw_path_t p = { 0 };
    if (!frame_ours(f)) {
        return;
    }
    if (!zw_routed(f)) {
        if (zw_htype(f) == ZW_HTYPE_ACK) {
            add_link(f->src, f->dst);
            if (f->dst == ZW_OWN_NODE) {
                zw_route_result(f->src, &p, true);      /* a MAC ACK to node 1 */
            }
        } else if (f->src == ZW_OWN_NODE && f->dst != ZW_NODE_BROADCAST) {
            seen(f->dst, &p);
        } else if (f->dst == ZW_OWN_NODE) {
            seen(f->src, &p);
        }
        return;
    }
    if (!f->has_route || f->nrep < 1 || f->nrep > ZW_ROUTE_MAX) {
        return;
    }
    observe_links(f);
    bool inbound = f->rflags & ZW_RFLAG_INBOUND;
    if (!inbound) {
        if (f->src == ZW_OWN_NODE) {
            path_from(f, false, &p);
            seen(f->dst, &p);
        } else if (f->dst == ZW_OWN_NODE) {
            path_from(f, true, &p);
            seen(f->src, &p);
        }
        return;
    }
    /* A routed ACK or error travels back over the original route: its src is
     * the original destination and the list is in original order. Counted
     * once, on the leg into the original source. */
    if (f->dst == ZW_OWN_NODE && f->hop == ZW_HOP_INTO_SRC) {
        path_from(f, false, &p);
        if (f->rflags & (ZW_RFLAG_ACK | ZW_RFLAG_ERROR)) {
            zw_route_result(f->src, &p, !(f->rflags & ZW_RFLAG_ERROR));
        }
    }
}

int zw_route_candidates(uint8_t node, zw_path_t *out, int max)
{
    int n = 0;
    if (s_table && node && node <= ZW_NODE_MAX) {
        const slot_t *slots = s_table[node];
        bool taken[ZW_PATHS_PER_NODE] = { 0 };
        while (n < max) {
            int best = -1;
            for (int i = 0; i < ZW_PATHS_PER_NODE; i++) {
                if (slots[i].used && !taken[i] && path_ok(&slots[i].path) &&
                    (best < 0 || score(&slots[i]) > score(&slots[best]))) {
                    best = i;
                }
            }
            if (best < 0) {
                break;
            }
            taken[best] = true;
            out[n++] = slots[best].path;
        }
    }
    if (n == 0 && max > 0) {
        memset(&out[0], 0, sizeof(out[0]));     /* nothing known: try direct */
        n = 1;
    }
    return n;
}

/* ---- route search ---- */

typedef struct {
    uint8_t    node;
    zw_path_t *out;
    int        n, max;
    uint8_t    reps[ZW_NODE_MAX];   /* the repeaters, ascending, not `node` */
    int        nreps;
} gen_t;

static void gen_add(gen_t *g, const zw_path_t *p)
{
    if (g->n >= g->max || find(g->node, p)) {
        return;                     /* full, or the table has it already */
    }
    for (int i = 0; i < g->n; i++) {
        if (same(&g->out[i], p)) {
            return;
        }
    }
    g->out[g->n++] = *p;
}

static bool on_path(const zw_path_t *p, uint8_t n)
{
    return memchr(p->rep, n, p->nrep) != NULL;
}

/* Every route of exactly `len` repeaters over proven links, ascending. */
static void gen_graph(gen_t *g, zw_path_t *p, int len, uint8_t at)
{
    if (p->nrep == len) {
        if (zw_linked(at, g->node)) {
            gen_add(g, p);
        }
        return;
    }
    for (int i = 0; i < g->nreps && g->n < g->max; i++) {
        uint8_t r = g->reps[i];
        if (zw_linked(at, r) && !on_path(p, r)) {
            p->rep[p->nrep++] = r;
            gen_graph(g, p, len, r);
            p->nrep--;
        }
    }
}

int zw_route_search_paths(uint8_t node, zw_path_t *out, int max)
{
    static gen_t g;                 /* too big for the link-layer task's stack */
    if (!s_table || !node_ok(node) || node == ZW_OWN_NODE || max <= 0) {
        return 0;
    }
    g = (gen_t){ .node = node, .out = out, .max = max };
    for (int r = 2; r <= ZW_NODE_MAX; r++) {
        if (r != node && zw_is_repeater(r)) {
            g.reps[g.nreps++] = r;
        }
    }
    zw_path_t p = { 0 };
    gen_add(&g, &p);                                /* direct */
    for (int len = 1; len <= ZW_ROUTE_MAX; len++) { /* proven all the way */
        gen_graph(&g, &p, len, ZW_OWN_NODE);
    }
    /* Then as the original CC tries them: each repeater node 1 reaches, alone, ... */
    p.nrep = 1;
    for (int i = 0; i < g.nreps; i++) {
        p.rep[0] = g.reps[i];
        if (zw_linked(ZW_OWN_NODE, p.rep[0])) {
            gen_add(&g, &p);
        }
    }
    /* ... then pairs, a proven first leg and middle link first */
    p.nrep = 2;
    for (int proven = 1; proven >= 0; proven--) {
        for (int i = 0; i < g.nreps; i++) {
            p.rep[0] = g.reps[i];
            if (!zw_linked(ZW_OWN_NODE, p.rep[0])) {
                continue;
            }
            for (int j = 0; j < g.nreps; j++) {
                p.rep[1] = g.reps[j];
                if (i != j && (proven ? zw_linked(p.rep[0], p.rep[1])
                                      : zw_linked(ZW_OWN_NODE, p.rep[1]))) {
                    gen_add(&g, &p);
                }
            }
        }
    }
    return g.n;
}

void zw_route_forget(uint8_t node)
{
    if (!s_table || node > ZW_NODE_MAX) {
        return;
    }
    for (int n = node ? node : 2; n <= (node ? node : ZW_NODE_MAX); n++) {
        memset(s_table[n], 0, sizeof(s_table[n]));
    }
    /* Every node: also what corrupt frames taught the graph (top of file),
     * so the log and NVS show what is used. */
    if (!node && declared()) {
        for (int a = 1; a <= ZW_NODE_MAX; a++) {
            if (!bit(s_listen, a)) {
                set_bit(s_reps, a, false);
            }
            if (!member(a)) {
                memset(s_links[a], 0, sizeof(s_links[a]));
                for (int b = 1; b <= ZW_NODE_MAX; b++) {
                    set_bit(s_links[b], a, false);
                }
            }
        }
        s_links_unsaved = true;
    }
    s_unsaved = true;
    s_save_soon = true;
}

/* ---- logging ---- */

static int fmt_mask(char *line, size_t cap, const uint8_t *m)
{
    int k = 0;
    for (int n = 1; n <= ZW_NODE_MAX && k < (int)cap; n++) {
        if (bit(m, n)) {
            k += snprintf(line + k, cap - k, " %d", n);
        }
    }
    return k;
}

void zw_log_routes(void)
{
    if (!s_table) {
        return;
    }
    ESP_LOGI(TAG, "route table (node: path ok/fail, last ok s ago):");
    uint32_t t = now_s();
    for (int node = 2; node <= ZW_NODE_MAX; node++) {
        char line[256];     /* 5 paths at <= 46 characters */
        int k = 0;
        for (int i = 0; i < ZW_PATHS_PER_NODE; i++) {
            const slot_t *s = &s_table[node][i];
            if (!s->used) {
                continue;
            }
            k += snprintf(line + k, sizeof(line) - k, "  ");
            if (!s->path.nrep) {
                k += snprintf(line + k, sizeof(line) - k, "direct");
            }
            for (int r = 0; r < s->path.nrep; r++) {
                k += snprintf(line + k, sizeof(line) - k, r ? ",%u" : "via %u", s->path.rep[r]);
            }
            k += snprintf(line + k, sizeof(line) - k, " %u/%u", s->ok, s->fail);
            if (s->last_ok_s) {
                k += snprintf(line + k, sizeof(line) - k, " %lus", (unsigned long)(t - s->last_ok_s));
            }
            if (k >= (int)sizeof(line)) {
                break;
            }
        }
        if (k) {
            ESP_LOGI(TAG, "%3d:%s", node, line);
        }
    }
    ESP_LOGI(TAG, "links proven (node: neighbours):");
    for (int node = 1; node <= ZW_NODE_MAX; node++) {
        char line[256];
        if (fmt_mask(line, sizeof(line), s_links[node])) {
            ESP_LOGI(TAG, "%3d:%s", node, line);
        }
    }
    char seen_rep[256] = "", ft[256] = "";
    fmt_mask(seen_rep, sizeof(seen_rep), s_reps);
    fmt_mask(ft, sizeof(ft), s_listen);
    ESP_LOGI(TAG, "repeaters seen:%s; FTs declared:%s", seen_rep[0] ? seen_rep : " none",
             ft[0] ? ft : " none");
}

void zw_route_clear(void)
{
    if (s_table) {
        memset(s_table, 0, (ZW_NODE_MAX + 1) * sizeof(*s_table));
    }
    if (s_links) {
        memset(s_links, 0, (ZW_NODE_MAX + 1) * sizeof(*s_links));
    }
    memset(s_reps, 0, sizeof(s_reps));
    memset(s_listen, 0, sizeof(s_listen));
    memset(s_member, 0, sizeof(s_member));
    s_unsaved = false;
    s_links_unsaved = false;
    s_save_soon = false;
}

/* ---- persistence ----
 * FTs never speak unless polled, so after a reboot there is no traffic to
 * learn the routes to the ones out of direct range from: they are kept in NVS.
 * Only paths and counts; times are uptime and mean nothing after a reboot. The
 * link graph and the repeaters seen are kept beside them, so a search after a
 * reboot has them too. */

#define ROUTES_NS       "zw"
#define ROUTES_KEY      "routes"
#define LINKS_KEY       "links"
#define REPS_KEY        "reps"
#define PERSIST_US      (30 * 60 * 1000000LL)   /* a flash write stalls the radio polling */

typedef struct __attribute__((packed)) {
    uint8_t  node;
    uint8_t  nrep;
    uint8_t  rep[ZW_ROUTE_MAX];
    uint16_t ok;
    uint16_t fail;
} stored_t;

#define LINKS_SIZE      ((ZW_NODE_MAX + 1) * sizeof(mask_t))

/* A fixed-size blob, or nothing: one of another size is from another build. */
static void load_fixed(nvs_handle_t h, const char *key, void *dst, size_t size)
{
    size_t len = 0;
    if (nvs_get_blob(h, key, NULL, &len) != ESP_OK || len != size ||
        nvs_get_blob(h, key, dst, &len) != ESP_OK) {
        memset(dst, 0, size);
    }
}

void zw_route_load(void)
{
    if (!s_table) {
        return;
    }
    nvs_handle_t h;
    stored_t *st = NULL;
    size_t len = 0;
    esp_err_t err = nvs_open(ROUTES_NS, NVS_READONLY, &h);
    if (err == ESP_OK) {
        load_fixed(h, LINKS_KEY, s_links, LINKS_SIZE);
        load_fixed(h, REPS_KEY, s_reps, sizeof(s_reps));
        err = nvs_get_blob(h, ROUTES_KEY, NULL, &len);
        if (err == ESP_OK && (len == 0 || len % sizeof(stored_t))) {
            err = ESP_ERR_INVALID_SIZE;
        }
        if (err == ESP_OK) {
            st = malloc(len);
            err = st ? nvs_get_blob(h, ROUTES_KEY, st, &len) : ESP_ERR_NO_MEM;
        }
        nvs_close(h);
    }
    if (err != ESP_OK) {
        free(st);
        ESP_LOGI(TAG, "no stored routes (%s)", esp_err_to_name(err));
        return;             /* learned from traffic, or searched for */
    }
    int n = (int)(len / sizeof(stored_t)), loaded = 0;
    for (int k = 0; k < n; k++) {
        zw_path_t p = { .nrep = st[k].nrep };
        if (st[k].nrep > ZW_ROUTE_MAX) {
            continue;
        }
        memcpy(p.rep, st[k].rep, ZW_ROUTE_MAX);
        slot_t *s = find_or_add(st[k].node, &p);
        if (s) {
            s->ok = st[k].ok;
            s->fail = st[k].fail;
            s->last_ok_s = s->ok ? 1 : 0;    /* worked once: still ahead of the untried */
            loaded++;
        }
    }
    free(st);
    s_unsaved = false;
    int nlinks = 0;
    for (int a = 1; a <= ZW_NODE_MAX; a++) {
        for (int b = a + 1; b <= ZW_NODE_MAX; b++) {
            nlinks += bit(s_links[a], b);
        }
    }
    ESP_LOGI(TAG, "%d stored route(s), %d link(s) loaded", loaded, nlinks);
}

static esp_err_t save_routes(nvs_handle_t h, int *saved)
{
    int n = 0;
    for (int node = 2; node <= ZW_NODE_MAX; node++) {
        for (int i = 0; i < ZW_PATHS_PER_NODE; i++) {
            n += s_table[node][i].used;
        }
    }
    *saved = n;
    if (!n) {
        esp_err_t err = nvs_erase_key(h, ROUTES_KEY);
        return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
    }
    stored_t *st = malloc(n * sizeof(stored_t));
    if (!st) {
        return ESP_ERR_NO_MEM;
    }
    int k = 0;
    for (int node = 2; node <= ZW_NODE_MAX; node++) {
        for (int i = 0; i < ZW_PATHS_PER_NODE; i++) {
            const slot_t *s = &s_table[node][i];
            if (s->used) {
                st[k] = (stored_t){ .node = (uint8_t)node, .nrep = s->path.nrep, .ok = s->ok,
                                    .fail = s->fail };
                memcpy(st[k].rep, s->path.rep, ZW_ROUTE_MAX);
                k++;
            }
        }
    }
    esp_err_t err = nvs_set_blob(h, ROUTES_KEY, st, n * sizeof(stored_t));
    free(st);
    return err;
}

void zw_route_persist(int64_t now_us)
{
    static int64_t next;
    if (!s_table || !(s_unsaved || s_links_unsaved) || (now_us < next && !s_save_soon)) {
        return;
    }
    next = now_us + PERSIST_US;
    s_save_soon = false;
    int n = 0;
    nvs_handle_t h;
    esp_err_t err = nvs_open(ROUTES_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        if (s_unsaved) {
            err = save_routes(h, &n);
        }
        if (err == ESP_OK && s_links_unsaved) {
            err = nvs_set_blob(h, LINKS_KEY, s_links, LINKS_SIZE);
            if (err == ESP_OK) {
                err = nvs_set_blob(h, REPS_KEY, s_reps, sizeof(s_reps));
            }
        }
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err == ESP_OK) {
        if (s_unsaved) {
            ESP_LOGI(TAG, "%d route(s) saved", n);
        }
        if (s_links_unsaved) {
            ESP_LOGI(TAG, "link graph saved");
        }
        s_unsaved = false;
        s_links_unsaved = false;
    } else {
        ESP_LOGW(TAG, "saving routes: %s", esp_err_to_name(err));
    }
}
