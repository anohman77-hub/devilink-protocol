/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * When things are sent; what they contain is ctl_rules.c. The timing follows
 * devilink-protocol-specification.md: section 5.1 for the 4-minute cycle, 5.3
 * for the boot and the sweep, 5.4 for the RS boot write, 6.2 for the pushes.
 */
#include "controller.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "ctl";

#define SEC(x)              ((int64_t)(x) * 1000000)

#define QUEUE_LEN           16
#define TASK_STACK          6144
#define TASK_PRIO           5       /* below the link layer */

/* Before the first frame: long enough to hear another CC, and to learn some
 * routes from the RSs' calls. */
#define LISTEN_US           SEC(30)
#define CYCLE_US            SEC(4 * 60)
#define SWEEP_US            SEC(4 * 3600)
/* An FT replies ~250 ms after our frame; a routed reply takes longer. */
#define REPLY_WAIT_US       SEC(2)
/* The RS stays awake after a 0x50 answer; the CC writes ~100 ms later. Given
 * up after a few calls, so as not to drain the RS's batteries. */
#define RS_INIT_DELAY_MS    100
#define RS_INIT_TRIES       3
/* The integral is saved when it has moved this much, at most this often. */
#define BASE_STEP           4
#define BASE_SAVE_US        SEC(3600)
/* This many frames from another CC within the time stop the transmitter. One
 * could, just, be a corrupt frame with the wrong source. */
#define OTHER_CC_FRAMES     2
#define OTHER_CC_US         SEC(600)

typedef struct {
    enum { M_RX, M_PUSH } kind;
    uint8_t src;                    /* M_RX: the sender; M_PUSH: the room */
    uint8_t len;
    int64_t t_us;
    uint8_t data[ZW_FRAME_MAX];     /* the payload */
} msg_t;

static ctl_config_t      s_cfg;
static QueueHandle_t     s_q;

/* ---- the rooms: s_lock ---- */
static SemaphoreHandle_t s_lock;
static ctl_room_t        s_room[CTL_ROOMS_MAX];
static ctl_state_t       s_state[CTL_ROOMS_MAX];
static int               s_n;               /* set once, before the task starts */
static ctl_info_t        s_info;

/* ---- the controller's task only ---- */
static dl_pairer_t       s_pair;            /* our requests */
static uint8_t           s_seq[ZW_NODE_MAX + 1];
static struct {
    bool    armed;
    bool    got;
    uint8_t node;
    uint8_t seq3;
} s_wait;

static volatile bool     s_other_cc;        /* the link layer's task sets it */

static void lock(void)   { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static int room_of(uint8_t node, bool rs)
{
    for (int i = 0; node && i < s_n; i++) {
        if ((rs ? s_room[i].rs : s_room[i].ft) == node) {
            return i;
        }
    }
    return -1;
}

/* ---- another CC --------------------------------------------------------- */

/*
 * Only the original CC itself puts an unrouted DEVIlink frame from node 1 on
 * the air (specification section 2.6), and this radio can't hear its own. If
 * one arrives with a valid MAC, somebody has switched the original back on.
 * On the link layer's task, so that its next ACK is already held back.
 */
void ctl_on_frame(const radio_frame_t *f)
{
    static int64_t first;
    zw_frame_t z;
    size_t from;
    if (!s_q || !f->cks_ok || f->repaired || !zw_parse_frame(f->data, f->len, &z) ||
        !dl_from_cc(&z) || z.dst == ZW_OWN_NODE ||
        dl_auth(s_cfg.key, z.payload, z.payload_len, &from) != ZW_AUTH_OK) {
        return;
    }
    lock();
    if (!s_info.other_cc || f->end_us - first > OTHER_CC_US) {
        first = f->end_us;
        s_info.other_cc = 0;
    }
    s_info.other_cc++;
    bool stop = s_info.other_cc >= OTHER_CC_FRAMES && !s_other_cc;
    unlock();
    if (stop) {
        s_other_cc = true;
        radio_tx_enable(false);
        ESP_LOGE(TAG, "ANOTHER CC IS ON THE AIR (%u->%u): transmit is off", z.src, z.dst);
    }
}

/* ---- sending ------------------------------------------------------------ */

static void dispatch(const msg_t *m);

/* Handles messages until `until`, or until *done. Every wait in the task goes
 * through here, so an RS that calls is answered whatever else is going on: it
 * listens only for a moment. */
static void pump(int64_t until, const bool *done)
{
    msg_t m;
    while (!(done && *done)) {
        int64_t left = until - esp_timer_get_time();
        if (left <= 0) {
            return;
        }
        if (xQueueReceive(s_q, &m, pdMS_TO_TICKS(left / 1000) + 1) == pdTRUE) {
            dispatch(&m);
        }
    }
}

/*
 * One request. With `wait`, also waits for the reply, which reply() stores.
 * Only the FT cycle waits: what an RS sets off doesn't, so waits never nest.
 */
static zw_status_t request(uint8_t node, ctl_req_t kind, uint8_t demand, bool wait)
{
    uint8_t pl[ZW_PAYLOAD_MAX];
    uint8_t seq = s_seq[node] = DL_SEQ_REQ | ((s_seq[node] + 1) & 7);
    size_t n = ctl_build_request(pl, sizeof(pl), s_cfg.key, kind, seq, demand);
    dl_pdu_t pdu;
    if (!n || dl_parse_pdu(s_cfg.key, pl, n, &pdu) != DL_OK) {
        ESP_LOGE(TAG, "could not build a %s", ctl_req_name(kind));
        return ZW_FAIL;
    }
    if (wait) {
        s_wait = (typeof(s_wait)){ .armed = true, .node = node, .seq3 = seq & 7 };
    }
    dl_pair_request(&s_pair, ZW_OWN_NODE, node, &pdu);
    zw_status_t st = zw_send(node, pl, n, NULL);
    if (st == ZW_OK && wait) {
        pump(esp_timer_get_time() + REPLY_WAIT_US, &s_wait.got);
    }
    if (wait) {
        lock();
        s_info.polls++;
        s_info.polls_missed += !s_wait.got;
        unlock();
        s_wait.armed = false;
    }
    if (st != ZW_OK && st != ZW_TX_OFF) {
        ESP_LOGW(TAG, "%s to node %u: %s", ctl_req_name(kind), node, zw_status_name(st));
    } else if (st == ZW_OK && wait && !s_wait.got) {
        ESP_LOGW(TAG, "%s to node %u: delivered, no reply", ctl_req_name(kind), node);
    }
    return st;
}

static uint8_t demand_of(int i)
{
    lock();
    uint8_t d = ctl_demand(&s_room[i], &s_state[i], &s_cfg.gains, esp_timer_get_time());
    unlock();
    return d;
}

/* A room's demand to its FT now, outside the cycle. */
static void push(int i, const char *why)
{
    uint8_t ft = s_room[i].ft, d = demand_of(i);
    if (ft) {
        ESP_LOGI(TAG, "%s: %s, demand %u to FT %u", s_room[i].name, why, d, ft);
        request(ft, CTL_FT_PUSH, d, false);
    }
}

/* ---- receiving ---------------------------------------------------------- */

/* An answer to one of our requests. */
static void reply(uint8_t src, const dl_pdu_t *pdu, int64_t t)
{
    dl_reg_t v[DL_REGS_MAX];
    int n = dl_pair_response(&s_pair, src, ZW_OWN_NODE, pdu, v);
    if (n < 0) {
        return;                     /* to a request we have stopped waiting for */
    }
    if (s_wait.armed && src == s_wait.node && (pdu->seq & 7) == s_wait.seq3) {
        s_wait.got = true;
    }
    lock();
    int i = room_of(src, false);
    if (i >= 0) {
        s_state[i].ft_us = t;
        for (int k = 0; k < n; k++) {
            if (v[k].id == DL_REG_FLOOR_TEMP && dl_temp_ok((int16_t)v[k].value)) {
                s_state[i].floor = (int16_t)v[k].value;
                s_state[i].floor_us = t;
            }
        }
    }
    unlock();
}

/*
 * An RS calls: take what it writes, answer what it reads, and only then see to
 * what that set in motion.
 */
static void rs_call(uint8_t src, const dl_pdu_t *req, int64_t t)
{
    lock();
    int i = room_of(src, true);
    if (i < 0) {
        s_info.unanswered++;
        unlock();
        ESP_LOGW(TAG, "node %u calls, but it is no room's RS: not answered", src);
        return;
    }
    ctl_room_t *room = &s_room[i];
    ctl_state_t *st = &s_state[i];
    bool sentinel = ctl_is_sentinel(req), changed = false;
    for (int k = 0; k < req->nwrite; k++) {
        ctl_write_t r = ctl_accept_write(room, st, &req->writes[k], sentinel, t);
        changed |= r == CTL_W_CHANGED;
        if (r == CTL_W_DISCARDED || r == CTL_W_UNKNOWN) {
            ESP_LOGW(TAG, "%s: RS %u writes %04x=%04x: %s", room->name, src, req->writes[k].id,
                     req->writes[k].value, r == CTL_W_UNKNOWN ? "unknown" : "discarded");
        }
    }
    st->rs_us = t;
    dl_reg_t v[DL_REGS_MAX];
    int n = 0;
    while (n < req->nread && ctl_serve(req->reads[n], room, st, &v[n].value)) {
        v[n].id = req->reads[n];
        n++;
    }
    bool init = !st->rs_init_done;
    ctl_room_t copy = *room;
    if (n == req->nread) {
        s_info.answers++;
        st->rs_init_tries += init;
    } else {
        s_info.unanswered++;
    }
    unlock();

    if (n < req->nread) {
        ESP_LOGE(TAG, "%s: RS %u reads %04x, which is unknown: not answered", copy.name, src,
                 req->reads[n]);
    } else {
        /* An answer in sub-protocol 0x50 instead of 0x10 also tells the RS to
         * stay awake: more is coming. */
        uint8_t pl[ZW_PAYLOAD_MAX];
        size_t len = dl_build_response(pl, sizeof(pl), s_cfg.key,
                                       init ? DL_PROTO_REG_RSP50 : DL_PROTO_REG,
                                       DL_SEQ_RSP | (req->seq & 7), 0x00, v, n);
        zw_status_t r = len ? zw_send(src, pl, len, NULL) : ZW_FAIL;
        ESP_LOGI(TAG, "%s: RS %u called, answer %s", copy.name, src, zw_status_name(r));

        if (init && r == ZW_OK) {
            vTaskDelay(pdMS_TO_TICKS(RS_INIT_DELAY_MS));
            r = request(src, CTL_RS_INIT, 0, false);
            lock();
            st->rs_init_done = r == ZW_OK || st->rs_init_tries >= RS_INIT_TRIES;
            unlock();
        }
    }
    if (changed) {
        if (s_cfg.on_change) {
            s_cfg.on_change(i, &copy);
        }
        push(i, "new setpoint at the RS");
    }
}

static void dispatch(const msg_t *m)
{
    if (m->kind == M_PUSH) {
        push(m->src, "new settings");
        return;
    }
    dl_pdu_t pdu;
    if (dl_parse_pdu(s_cfg.key, m->data, m->len, &pdu) != DL_OK) {
        return;                     /* not a register PDU, or corrupt */
    }
    if (pdu.type == DL_TYPE_REQ) {
        rs_call(m->src, &pdu, m->t_us);
    } else {
        reply(m->src, &pdu, m->t_us);
    }
}

void ctl_on_rx(const zw_rx_t *rx)
{
    if (!s_q || rx->broadcast || rx->payload_len > ZW_FRAME_MAX) {
        return;
    }
    msg_t m = { .kind = M_RX, .src = rx->src, .len = (uint8_t)rx->payload_len,
                .t_us = esp_timer_get_time() };
    memcpy(m.data, rx->payload, rx->payload_len);
    if (xQueueSend(s_q, &m, 0) != pdTRUE) {
        ESP_LOGW(TAG, "too busy: a frame from node %u is lost", rx->src);
    }
}

/* ---- the schedule ------------------------------------------------------- */

/* One FT's turn in the 4-minute cycle. */
static void ft_turn(int i, bool sweep)
{
    uint8_t ft = s_room[i].ft, d = demand_of(i);
    request(ft, sweep ? CTL_FT_SWEEP : CTL_FT_POLL, d, true);
    request(ft, sweep ? CTL_FT_SWEEP_STATUS : CTL_FT_STATUS, 0, true);

    lock();
    ctl_state_t st = s_state[i];
    unlock();
    if (st.floor_us) {
        ESP_LOGI(TAG, "%s: demand %u, floor %d.%02d C", s_room[i].name, d, st.floor / 100,
                 st.floor % 100);
    } else {
        ESP_LOGI(TAG, "%s: demand %u, floor not heard yet", s_room[i].name, d);
    }
}

/*
 * After a break nobody knows what the FTs last heard, so each is set to 0
 * first and then given its real value, as the original CC does.
 */
static void boot_walk(void)
{
    for (int i = 0; i < s_n && !s_other_cc; i++) {
        if (s_room[i].ft) {
            request(s_room[i].ft, CTL_FT_PUSH, 0, true);
            request(s_room[i].ft, CTL_FT_BOOT_STATUS, 0, true);
            ft_turn(i, false);
        }
    }
}

/* Hands over integrals that have moved enough to be worth a flash write. */
static void keep_integrals(int64_t now)
{
    static int64_t next = BASE_SAVE_US;
    if (now < next) {
        return;
    }
    next = now + BASE_SAVE_US;
    for (int i = 0; i < s_n; i++) {
        lock();
        int base = (int)(s_state[i].air_i + 0.5f);
        bool moved = abs(base - s_room[i].base) >= BASE_STEP;
        if (moved) {
            s_room[i].base = (uint8_t)base;
        }
        ctl_room_t copy = s_room[i];
        unlock();
        if (moved && s_cfg.on_change) {
            s_cfg.on_change(i, &copy);
        }
    }
}

static void set_phase(ctl_phase_t p)
{
    lock();
    s_info.phase = p;
    unlock();
    ESP_LOGI(TAG, "%s", ctl_phase_name(p));
}

static void stopped(void)
{
    set_phase(CTL_STOPPED);
    while (1) {
        ESP_LOGE(TAG, "stopped: another CC is on the air, or was. Only one may be. The rooms "
                 "get no heat from here. Switch the other one off and restart, or go back to "
                 "listening with `mode sniff`");
        vTaskDelay(pdMS_TO_TICKS(60000));
        xQueueReset(s_q);
    }
}

static void task(void *arg)
{
    (void)arg;
    set_phase(CTL_LISTENING);
    pump(esp_timer_get_time() + LISTEN_US, NULL);
    if (s_other_cc) {
        stopped();
    }
    esp_err_t err = radio_tx_enable(true);
    if (s_other_cc) {                       /* heard in that very moment */
        radio_tx_enable(false);
        stopped();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "transmit can't be turned on: %s", esp_err_to_name(err));
    }

    int turns[CTL_ROOMS_MAX], n = 0;
    for (int i = 0; i < s_n; i++) {
        if (s_room[i].ft) {
            turns[n++] = i;
        }
    }
    set_phase(CTL_BOOT_WALK);
    boot_walk();
    set_phase(CTL_RUNNING);

    int turn = 0;
    bool sweep = false;
    int64_t now = esp_timer_get_time();
    int64_t next_sweep = now;               /* the first cycle after the walk sweeps */
    int64_t next = now + CYCLE_US / (n ? n : 1);
    while (1) {
        while ((now = esp_timer_get_time()) < next && !s_other_cc) {
            pump(next < now + SEC(1) ? next : now + SEC(1), NULL);
        }
        if (s_other_cc) {
            stopped();
        }
        keep_integrals(now);
        if (turn == 0) {
            sweep = now >= next_sweep;
            next_sweep = sweep ? now + SWEEP_US : next_sweep;
            lock();
            s_info.cycles++;
            unlock();
        }
        if (n) {
            ft_turn(turns[turn], sweep);
            turn = (turn + 1) % n;
        }
        /* spread evenly over the cycle; a late turn is not caught up */
        next += CYCLE_US / (n ? n : 1);
        now = esp_timer_get_time();
        next = next < now ? now : next;
    }
}

/* ---- the rest of the API ------------------------------------------------ */

esp_err_t ctl_start(const ctl_config_t *cfg, const ctl_room_t *rooms, int n)
{
    ESP_RETURN_ON_FALSE(!s_q, ESP_ERR_INVALID_STATE, TAG, "already started");
    ESP_RETURN_ON_FALSE(n > 0 && n <= CTL_ROOMS_MAX, ESP_ERR_INVALID_ARG, TAG, "%d rooms", n);
    s_cfg = *cfg;
    s_n = n;
    memcpy(s_room, rooms, n * sizeof(rooms[0]));
    for (int i = 0; i < n; i++) {
        s_state[i].air_i = s_room[i].on ? s_room[i].base : 0;
        /* The link layer learns routes only from frames between devices it
         * knows, and uses FTs, which are always awake, as repeaters. */
        if (s_room[i].ft) {
            zw_set_listening(s_room[i].ft, true);
        }
        if (s_room[i].rs) {
            zw_set_member(s_room[i].rs, true);
        }
    }
    s_lock = xSemaphoreCreateMutex();
    QueueHandle_t q = xQueueCreate(QUEUE_LEN, sizeof(msg_t));
    ESP_RETURN_ON_FALSE(s_lock && q, ESP_ERR_NO_MEM, TAG, "no memory");
    s_q = q;
    ESP_RETURN_ON_FALSE(xTaskCreate(task, "ctl", TASK_STACK, NULL, TASK_PRIO, NULL) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "no memory for the task");
    return ESP_OK;
}

bool ctl_get_room(int i, ctl_room_t *cfg, ctl_state_t *st)
{
    if (!s_q || i < 0 || i >= s_n) {
        return false;
    }
    lock();
    if (cfg) {
        *cfg = s_room[i];
    }
    if (st) {
        *st = s_state[i];
    }
    unlock();
    return true;
}

esp_err_t ctl_set_room(int i, const ctl_room_t *cfg)
{
    if (!s_q || i < 0 || i >= s_n) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    uint8_t ft = s_room[i].ft, rs = s_room[i].rs;
    s_room[i] = *cfg;
    s_room[i].ft = ft;
    s_room[i].rs = rs;
    unlock();
    msg_t m = { .kind = M_PUSH, .src = (uint8_t)i };
    return xQueueSend(s_q, &m, pdMS_TO_TICKS(1000)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

void ctl_get_info(ctl_info_t *out)
{
    if (!s_q) {
        memset(out, 0, sizeof(*out));
        return;
    }
    lock();
    *out = s_info;
    unlock();
}

const char *ctl_phase_name(ctl_phase_t p)
{
    switch (p) {
    case CTL_LISTENING: return "listening before the first transmission";
    case CTL_BOOT_WALK: return "setting every FT to 0, then to its demand";
    case CTL_RUNNING:   return "running";
    default:            return "STOPPED, another CC heard";
    }
}
