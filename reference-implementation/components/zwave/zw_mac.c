/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Andreas Öhman. See LICENSE. */
/*
 * The MAC of node 1, ITU-T G.9959 Annex A.4, and the task that owns the
 * radio. Clause numbers below are that annex's.
 */
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "zw_internal.h"

static const char *TAG = "zw_mac";

/* The idle poll sleeps one tick, and the radio must be polled every ms. */
_Static_assert(configTICK_RATE_HZ >= 1000, "set CONFIG_FREERTOS_HZ=1000");

/* Tables A.27 and A.48, and A.3.1.9 */
#define TURNAROUND_US       1000    /* aPhyTurnaroundTimeRXTX: no reply sooner */
#define CCA_THRESHOLD_DBM   (-80)
#define CCA_RETRY_MS        1100    /* macCCARetryDuration */
#define MAX_FRAME_RETRIES   2       /* aMacMaxFrameRetries */
#define BACKOFF_MIN_MS      10      /* aMacMinRetransmitDelay */
#define BACKOFF_MAX_MS      40      /* aMacMaxRetransmitDelay */
/* The standard's floor is 7.2 ms. An FT's ACK completes 5..7 ms after our
 * frame ends, and it is read up to 1 ms later. */
#define ACK_WAIT_MS         20
/* Before a routed ACK, sent outside the job queue: a short look for a clear
 * channel, not the full macCCARetryDuration. */
#define SEND_NOW_CCA_MS     20

#define DUP_WINDOW_US       (1000 * 1000)
#define DUP_SLOTS           8

#define TASK_STACK          6144
#define TASK_PRIO           6
#define TASK_CORE           0

uint32_t zw_home;

static zw_frame_cb_t s_on_frame;
static zw_auth_cb_t  s_auth;
static TaskHandle_t  s_task;
static uint8_t       s_seq;
static zw_counts_t   s_counts;

/* ---- job state ---- */
typedef enum { J_IDLE, J_CCA, J_WAIT_ACK, J_BACKOFF, J_DONE } jstate_t;
static zw_mac_job_t s_job;
static jstate_t     s_jstate = J_IDLE;
static int64_t      s_jdeadline;
static int64_t      s_cca_since;
static int          s_sends;
static zw_status_t  s_jresult;
static int64_t      s_hold_until;       /* zw_mac_hold(): no job is sent before */

/* ---- duplicate filter ---- */
static struct {
    int64_t  t;
    uint8_t  src, seq, kind;
    uint32_t hash;
} s_dups[DUP_SLOTS];
static int s_dup_next;

void zw_get_counts(zw_counts_t *out)
{
    *out = s_counts;        /* written by the link-layer task only */
}

void zw_mac_count_send(zw_status_t st, int sends)
{
    if (st == ZW_TX_OFF) {
        return;
    }
    s_counts.tx_sends++;
    s_counts.tx_copies += (uint32_t)sends;
    s_counts.tx_lost += st != ZW_OK;
}

const char *zw_status_name(zw_status_t s)
{
    switch (s) {
    case ZW_OK:           return "ok";
    case ZW_NO_ACK:       return "no ACK";
    case ZW_NO_CCA:       return "channel busy";
    case ZW_ROUTE_FAILED: return "every route failed";
    case ZW_TX_OFF:       return "transmit is off";
    default:              return "failed";
    }
}

uint8_t zw_mac_next_seq(void)
{
    s_seq = s_seq % 15 + 1;     /* A.4.2.3.7: 0x1..0xF, 0xF followed by 0x1 */
    return s_seq;
}

/* ---- transmission jobs: A.4.4.1.1 CCA, A.4.4.1.4.3 retransmission ---- */

int64_t zw_mac_backoff_us(void)
{
    return (BACKOFF_MIN_MS * 1000LL) +
           esp_random() % ((BACKOFF_MAX_MS - BACKOFF_MIN_MS) * 1000u);
}

void zw_mac_submit(const zw_mac_job_t *job)
{
    s_job = *job;
    s_sends = 0;
    s_jstate = J_CCA;
    s_cca_since = esp_timer_get_time();
}

bool zw_mac_busy(void)
{
    return s_jstate != J_IDLE && s_jstate != J_DONE;
}

zw_status_t zw_mac_result(int *sends)
{
    *sends = s_sends;
    s_jstate = J_IDLE;
    return s_jresult;
}

int zw_mac_cancel(void)
{
    s_jstate = J_IDLE;
    return s_sends;
}

void zw_mac_hold(int ms)
{
    int64_t until = esp_timer_get_time() + ms * 1000LL;
    if (until > s_hold_until) {
        s_hold_until = until;
    }
}

static void job_done(zw_status_t st)
{
    s_jresult = st;
    s_jstate = J_DONE;
}

static void job_poll(int64_t now)
{
    switch (s_jstate) {
    case J_CCA:
        if (!radio_tx_enabled()) {
            job_done(ZW_TX_OFF);
            return;
        }
        if (now < s_hold_until) {
            s_cca_since = now;
            return;
        }
        /* A frame arriving is a busy channel, and reading the RSSI over SPI
         * mid-frame would corrupt it: wait it out. */
        if (radio_rx_busy() || radio_rssi_dbm() >= CCA_THRESHOLD_DBM) {
            if (now - s_cca_since > CCA_RETRY_MS * 1000LL) {
                job_done(ZW_NO_CCA);
            }
            return;
        }
        if (radio_tx_raw(s_job.frame, s_job.len, false) != ESP_OK) {
            job_done(ZW_FAIL);
            return;
        }
        s_sends++;
        if (!s_job.want_ack) {
            job_done(ZW_OK);
            return;
        }
        s_jstate = J_WAIT_ACK;
        s_jdeadline = esp_timer_get_time() + ACK_WAIT_MS * 1000LL;
        return;
    case J_WAIT_ACK:
        if (now < s_jdeadline) {
            return;
        }
        if (s_sends > MAX_FRAME_RETRIES) {
            job_done(ZW_NO_ACK);
            return;
        }
        /* random backoff, then the same frame with the same seq */
        s_jstate = J_BACKOFF;
        s_jdeadline = now + zw_mac_backoff_us();
        return;
    case J_BACKOFF:
        if (now >= s_jdeadline) {
            s_jstate = J_CCA;
            s_cca_since = now;
        }
        return;
    default:
        return;
    }
}

/* A.4.2.3.7: the sequence number must match, accepting 0 from legacy nodes;
 * A.4.4.1.4.3: and the home ID (checked by the caller) and the source. */
static void ack_received(const zw_frame_t *f)
{
    if (s_jstate == J_WAIT_ACK && s_job.want_ack && f->src == s_job.ack_from &&
        (zw_seq(f) == s_job.seq || zw_seq(f) == 0)) {
        job_done(ZW_OK);
    }
}

/* ---- replies outside the queue ---- */

void zw_mac_send_now(const uint8_t *frame, size_t len, int64_t after_us, bool cca,
                     bool low_power)
{
    if (!radio_tx_enabled()) {
        return;
    }
    /* A.4.4.1.4.2: not before aPhyTurnaroundTimeRXTX after the last symbol */
    int64_t wait = after_us + TURNAROUND_US - esp_timer_get_time();
    if (wait > 0) {
        esp_rom_delay_us((uint32_t)wait);
    }
    if (cca) {
        int64_t give_up = esp_timer_get_time() + SEND_NOW_CCA_MS * 1000LL;
        while (radio_rssi_dbm() >= CCA_THRESHOLD_DBM && esp_timer_get_time() < give_up) {
            esp_rom_delay_us(200);
        }
    }
    /* A.4.2.3.3: a low-power frame gets its ACK at low power */
    if (low_power) {
        radio_set_pa(RADIO_PA_LOW);
    }
    radio_tx_raw(frame, len, true);
    if (low_power) {
        radio_set_pa(RADIO_PA_10DBM);
    }
}

static void send_mac_ack(const zw_frame_t *f, const radio_frame_t *rf, uint8_t to)
{
    uint8_t ack[ZW_FRAME_MIN];
    size_t n = zw_build_ack(ack, sizeof(ack), zw_home, ZW_OWN_NODE, to, zw_seq(f));
    zw_mac_send_now(ack, n, rf->end_us, false, f->fc1 & ZW_FC1_LOW_POWER);
}

/* ---- duplicates ---- */

/* A sender whose ACK was lost repeats a frame we already have (A.4.4.2): ACK
 * it again, but pass it up only once. */
static bool duplicate(const zw_frame_t *f, int64_t now)
{
    uint32_t h = 2166136261u;                   /* FNV-1a over the payload */
    for (size_t i = 0; i < f->payload_len; i++) {
        h = (h ^ f->payload[i]) * 16777619u;
    }
    uint8_t kind = zw_htype(f) | (f->rflags << 4);
    for (int i = 0; i < DUP_SLOTS; i++) {
        if (s_dups[i].t && now - s_dups[i].t < DUP_WINDOW_US && s_dups[i].src == f->src &&
            s_dups[i].seq == zw_seq(f) && s_dups[i].kind == kind && s_dups[i].hash == h) {
            return true;
        }
    }
    s_dups[s_dup_next].t = now;
    s_dups[s_dup_next].src = f->src;
    s_dups[s_dup_next].seq = zw_seq(f);
    s_dups[s_dup_next].kind = kind;
    s_dups[s_dup_next].hash = h;
    s_dup_next = (s_dup_next + 1) % DUP_SLOTS;
    return false;
}

/* ---- reception: A.4.4.1.3 ---- */

/* Before anything sees a frame: one bit off is put back when it is certain
 * which one (zw_repair_frame). The frame is then used like a good one. */
static void repair(radio_frame_t *rf)
{
    zw_repair_t r;
    if (!rf->cks_ok && zw_repair_frame(rf->data, rf->len, zw_home, s_auth, &r)) {
        rf->cks_ok = true;
        rf->repaired = true;
        s_counts.rx_repaired++;
        ESP_LOGD(TAG, "repaired %u -> %u: byte %u was 0x%02x (%s)", rf->data[4], rf->data[8],
                 r.byte, r.was, r.field);
    }
}

static void handle(const radio_frame_t *rf)
{
    zw_frame_t f;
    if (!rf->cks_ok || !zw_parse_frame(rf->data, rf->len, &f) || f.home != zw_home) {
        s_counts.rx_other++;
        return;
    }
    s_counts.rx_good += !rf->repaired;
    uint8_t tx = f.src, rx = f.dst;
    if (zw_routed(&f) && (!f.has_route || f.nrep < 1 || f.nrep > ZW_ROUTE_MAX ||
                          !zw_route_leg(&f, &tx, &rx))) {
        return;                                 /* malformed routing header */
    }
    zw_route_observe(&f);

    uint8_t ht = zw_htype(&f);
    if (ht == ZW_HTYPE_ACK) {
        if (!zw_routed(&f) && f.dst == ZW_OWN_NODE) {
            ack_received(&f);
        }
        return;
    }
    bool broadcast = ht == ZW_HTYPE_SINGLECAST && !zw_routed(&f) && f.dst == ZW_NODE_BROADCAST;
    bool multicast = ht == ZW_HTYPE_MULTICAST &&
                     zw_multicast_includes(rf->data, rf->len, ZW_OWN_NODE);
    if (!(ht == ZW_HTYPE_SINGLECAST && rx == ZW_OWN_NODE) && !broadcast && !multicast) {
        return;
    }
    if (zw_routed(&f) && f.dst != ZW_OWN_NODE) {
        ESP_LOGW(TAG, "asked to repeat %u -> %u: node 1 does not repeat", f.src, f.dst);
        return;
    }

    /* A.4.4.1.3: a singlecast for us with ACK Req gets an ACK; never a
     * broadcast or multicast. For a routed copy the ACK goes to the node that
     * put it on air. */
    if (ht == ZW_HTYPE_SINGLECAST && !broadcast && (f.fc1 & ZW_FC1_ACK_REQ)) {
        send_mac_ack(&f, rf, tx);
    }
    bool dup = duplicate(&f, rf->end_us);
    if (zw_routed(&f)) {
        zw_nwk_rx(&f, rf, dup);
    } else if (!dup) {
        zw_nwk_deliver(&f, rf);
    }
}

static void task(void *arg)
{
    (void)arg;
    while (1) {
        radio_frame_t rf;
        if (radio_rx_poll(&rf)) {
            repair(&rf);
            handle(&rf);                        /* replies first, then the log */
            if (s_on_frame) {
                s_on_frame(&rf);
            }
        }
        int64_t now = esp_timer_get_time();
        job_poll(now);
        zw_nwk_poll(now);
        if (!zw_mac_busy() && !radio_rx_busy()) {
            zw_route_persist(now);              /* a flash write: not mid-frame */
        }
        if (radio_rx_busy()) {
            esp_rom_delay_us(100);              /* mid-frame: keep up with the FIFO */
        } else {
            ulTaskNotifyTake(pdTRUE, 1);        /* 1 ms, or at once for a new request */
        }
    }
}

void zw_mac_wake(void)
{
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

esp_err_t zw_start(const zw_config_t *cfg)
{
    ESP_RETURN_ON_FALSE(cfg->home, ESP_ERR_INVALID_ARG, TAG, "no home ID");
    zw_home = cfg->home;
    s_auth = cfg->auth;
    s_on_frame = cfg->on_frame;
    ESP_RETURN_ON_ERROR(zw_route_init(), TAG, "routes");
    zw_route_load();
    ESP_RETURN_ON_ERROR(zw_nwk_init(cfg->on_rx), TAG, "nwk");
    BaseType_t ok = xTaskCreatePinnedToCore(task, "zwave", TASK_STACK, NULL, TASK_PRIO,
                                            &s_task, TASK_CORE);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "task");
    ESP_LOGI(TAG, "link layer up as node %u of %08lX", ZW_OWN_NODE, (unsigned long)zw_home);
    return ESP_OK;
}
