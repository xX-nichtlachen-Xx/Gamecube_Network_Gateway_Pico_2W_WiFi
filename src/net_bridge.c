// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright (C) 2026 The GameCube Broadband Gateway authors
#include "net_bridge.h"

#include <string.h>

#include "config.h"
#include "exi_phy.h"
#include "pico/cyw43_arch.h"
#include "pico/time.h"

#define POLL_MS    250   /* link state check */
#define JOIN_MS    15000 /* time a join may take before we give up on it */
#define FAIL_POLLS 4     /* a failure must last this many checks: the driver may
                            still recover, and events of the last join trickle in */
#define SETTLE_MS  300   /* between leaving one network and joining the next */
#define ROUND_MS   5000  /* extra pause after the whole list has failed */
#define RETRIES    3     /* more tries on the same network after a drop-out */

static bba_t *s_bba;
static volatile bool s_connected;
static net_stats_t s_stats;

static net_entry_t s_list[NET_MAX];
static int s_count, s_cur = -1;
static int s_retries; /* left for s_cur before moving on */
static int s_fails;   /* consecutive checks that saw a failure */
static enum { ST_IDLE, ST_SETTLE, ST_JOIN, ST_UP } s_state;
static absolute_time_t s_next_check, s_deadline; /* end of ST_SETTLE / ST_JOIN */

/* ---- frames waiting for the console ------------------------------------------
 * The receive ring holds only two full-size frames, so a burst from Wi-Fi
 * easily fills it, and the driver reuses its buffer at once. What does not fit
 * waits here, in order. If the console frees nothing for NET_RX_STALL_MS,
 * frames are dropped until one fits again. Only with the driver's lock held.
 */

typedef struct {
    uint16_t len;
    uint8_t data[BBA_FRAME_MAX];
} rx_slot_t;

static rx_slot_t s_rxq[NET_RX_QUEUE];
static unsigned s_rxq_head;
static volatile unsigned s_rxq_count;
static absolute_time_t s_rx_wait_since; /* the first one waits since then */
static bool s_rx_stalled;               /* the console frees nothing: frames are dropped */

static void rx_deliver(const uint8_t *frame, size_t len)
{
    if (bba_net_rx(s_bba, frame, len)) {
        s_rx_stalled = false;
    }
}

static void rx_drain(void)
{
    while (s_rxq_count) {
        bba_net_time(s_bba, time_us_32());
        const rx_slot_t *q = &s_rxq[s_rxq_head];
        if (!s_rx_stalled && bba_net_rx_must_wait(s_bba, q->data, q->len)) {
            if (absolute_time_diff_us(s_rx_wait_since, get_absolute_time()) <
                (int64_t)NET_RX_STALL_MS * 1000) {
                return;
            }
            s_rx_stalled = true;
        }
        rx_deliver(q->data, q->len);
        s_rxq_head = s_rxq_head + 1 < NET_RX_QUEUE ? s_rxq_head + 1 : 0;
        s_rxq_count--;
        s_rx_wait_since = get_absolute_time();
    }
}

static void rx_frame(const uint8_t *frame, size_t len)
{
    rx_drain(); /* the ones before it go first */
    bba_net_time(s_bba, time_us_32());
    if (len > BBA_FRAME_MAX || NET_RX_STALL_MS == 0 ||
        (!s_rxq_count && (s_rx_stalled || !bba_net_rx_must_wait(s_bba, frame, len)))) {
        rx_deliver(frame, len); /* or drop it: filter, receiver off, console hung */
        return;
    }
    if (s_rxq_count >= NET_RX_QUEUE) {
        s_stats.from_air_drop++;
        return;
    }
    if (!s_rxq_count) {
        s_rx_wait_since = get_absolute_time();
    }
    rx_slot_t *q = &s_rxq[(s_rxq_head + s_rxq_count) % NET_RX_QUEUE];
    q->len = (uint16_t)len;
    memcpy(q->data, frame, len);
    s_rxq_count++;
    s_stats.from_air_held++;
}

/* ---- driver callbacks ------------------------------------------------------
 * The SDK's no-lwIP stubs of these panic, so all of them are overridden. They
 * run in the driver's async context on core 0, which is the one and only
 * "NET context" of bba.h.
 */

void cyw43_cb_process_ethernet(void *cb_data, int itf, size_t len, const uint8_t *buf)
{
    (void)cb_data;
    if (itf != CYW43_ITF_STA || !s_bba) {
        return;
    }
    s_stats.from_air++;
    rx_frame(buf, len);
}

void cyw43_cb_tcpip_set_link_up(cyw43_t *self, int itf)
{
    (void)self;
    if (itf != CYW43_ITF_STA) {
        return;
    }
    s_connected = true;
    if (s_bba) {
        bba_set_link(s_bba, true); /* the console sees "cable plugged in" */
    }
}

void cyw43_cb_tcpip_set_link_down(cyw43_t *self, int itf)
{
    (void)self;
    if (itf != CYW43_ITF_STA) {
        return;
    }
    if (s_connected) {
        s_stats.disconnects++;
    }
    s_connected = false;
    if (s_bba) {
        bba_set_link(s_bba, false);
    }
}

int cyw43_tcpip_link_status(cyw43_t *self, int itf)
{
    return cyw43_wifi_link_status(self, itf);
}

/* The driver (SDK 2.3.1) refers to this lwIP function even without lwIP. It is
 * only called for frames sent as a pbuf, which never happens here. */
struct pbuf;
uint16_t pbuf_copy_partial(const struct pbuf *p, void *dst, uint16_t len, uint16_t offset);
uint16_t pbuf_copy_partial(const struct pbuf *p, void *dst, uint16_t len, uint16_t offset)
{
    (void)p, (void)dst, (void)len, (void)offset;
    return 0;
}

/* ---- API ------------------------------------------------------------------ */

bool net_bridge_init(void)
{
    if (cyw43_arch_init() != 0) {
        return false;
    }
    cyw43_arch_enable_sta_mode();
    /* No power saving: it would hold frames for the console for up to a
     * beacon interval. Latency matters more than the 30 mA it saves. */
    cyw43_wifi_pm(&cyw43_state, CYW43_NONE_PM);
    return true;
}

void net_bridge_get_mac(uint8_t mac[6])
{
    cyw43_wifi_get_mac(&cyw43_state, CYW43_ITF_STA, mac);
}

/* ---- joining --------------------------------------------------------------- */

/* Off the network, as far as the console is concerned. */
static void link_down(void)
{
    cyw43_thread_enter(); /* keeps the callbacks out */
    s_connected = false;
    if (s_bba) {
        bba_set_link(s_bba, false);
    }
    cyw43_thread_exit();
}

/* Drop whatever is going on and join entry i after a pause. */
static void go_to(int i, uint32_t pause_ms)
{
    if (s_state != ST_IDLE) {
        link_down();
        cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
    }
    s_cur = i;
    s_state = ST_SETTLE;
    s_deadline = make_timeout_time_ms(pause_ms);
}

static void join(void)
{
    const net_cred_t *n = &s_list[s_cur].cred;
    uint32_t auth = n->pass[0] ? CYW43_AUTH_WPA2_AES_PSK : CYW43_AUTH_OPEN;
    link_down(); /* in case the old network got through once more */
    cyw43_arch_wifi_connect_async(n->ssid, n->pass[0] ? n->pass : NULL, auth);
    s_state = ST_JOIN;
    s_fails = 0;
    s_deadline = make_timeout_time_ms(JOIN_MS);
}

static void join_failed(const char *why)
{
    s_list[s_cur].result = why;
    if (s_retries > 0) {
        s_retries--;
        go_to(s_cur, SETTLE_MS);
    } else if (s_cur + 1 < s_count) {
        go_to(s_cur + 1, SETTLE_MS);
    } else {
        go_to(0, ROUND_MS);
    }
}

static const char *fail_text(int status)
{
    switch (status) {
    case CYW43_LINK_BADAUTH:
        return "wrong password";
    case CYW43_LINK_NONET:
        return "network not found";
    case CYW43_LINK_DOWN: /* the access point threw us out again */
        return "refused (wrong password?)";
    default:
        return "connection failed";
    }
}

/* The driver's link status reads JOIN from the moment a join starts, so it
 * only tells failures. Success is the link-up callback (s_connected). */
static void link_poll(void)
{
    switch (s_state) {
    case ST_IDLE:
        break;
    case ST_SETTLE:
        if (time_reached(s_deadline)) {
            join();
        }
        break;
    case ST_JOIN: {
        if (s_connected) {
            s_state = ST_UP;
            s_list[s_cur].result = "worked";
            break;
        }
        cyw43_thread_enter();
        int status = cyw43_wifi_link_status(&cyw43_state, CYW43_ITF_STA);
        cyw43_thread_exit();
        s_fails = status <= CYW43_LINK_DOWN ? s_fails + 1 : 0;
        if (s_fails >= FAIL_POLLS) {
            join_failed(fail_text(status));
        } else if (time_reached(s_deadline)) {
            join_failed("no answer");
        }
        break;
    }
    case ST_UP:
        if (!s_connected) {
            s_retries = RETRIES;
            s_list[s_cur].result = "connection lost";
            go_to(s_cur, SETTLE_MS);
        }
        break;
    }
}

/* ---- network list ---------------------------------------------------------- */

static void copy_str(char *dst, size_t size, const char *src)
{
    memset(dst, 0, size);
    strncpy(dst, src, size - 1);
}

bool net_bridge_add(const char *ssid, const char *pass, bool stored)
{
    if (!ssid[0] || s_count >= NET_MAX) {
        return false;
    }
    net_entry_t *e = &s_list[s_count++];
    copy_str(e->cred.ssid, sizeof(e->cred.ssid), ssid);
    copy_str(e->cred.pass, sizeof(e->cred.pass), pass);
    e->stored = stored;
    e->result = "not tried yet";
    if (s_bba && s_state == ST_IDLE) { /* started with an empty list */
        go_to(0, 0);
    }
    return true;
}

void net_bridge_remove(int i)
{
    if (i < 0 || i >= s_count) {
        return;
    }
    s_count--;
    memmove(&s_list[i], &s_list[i + 1], (size_t)(s_count - i) * sizeof(s_list[0]));
    if (i < s_cur) {
        s_cur--;
    } else if (i == s_cur) {
        s_retries = 0;
        go_to(0, SETTLE_MS);
        if (!s_count) {
            s_cur = -1;
            s_state = ST_IDLE;
        }
    }
}

void net_bridge_set_pass(int i, const char *pass)
{
    if (i < 0 || i >= s_count) {
        return;
    }
    copy_str(s_list[i].cred.pass, sizeof(s_list[i].cred.pass), pass);
}

void net_bridge_use(int i)
{
    if (!s_bba || i < 0 || i >= s_count) {
        return;
    }
    s_retries = RETRIES;
    go_to(i, SETTLE_MS);
}

int net_bridge_count(void)
{
    return s_count;
}

const net_entry_t *net_bridge_entry(int i)
{
    return i >= 0 && i < s_count ? &s_list[i] : NULL;
}

int net_bridge_current(void)
{
    return s_cur;
}

void net_bridge_start(bba_t *bba)
{
    s_bba = bba;
    s_next_check = get_absolute_time();
    if (s_count) {
        go_to(0, 0);
    }
}

static void rx_poll(void)
{
    if (s_rxq_count) {
        cyw43_thread_enter(); /* keeps the callbacks out */
        rx_drain();
        cyw43_thread_exit();
    }
}

void net_bridge_poll(void)
{
    /* Console -> Wi-Fi. cyw43_send_ethernet() copies the frame out to the
     * chip before it returns, so the buffer can go straight back. If the chip
     * accepts nothing, it blocks for a second and gives up. The console may be
     * waiting for these buffers, so the rest is then dropped without another
     * try. */
    const uint8_t *data;
    size_t len;
    uint32_t token;
    bool stuck = false;
    rx_poll();
    for (int n = 0; n < EXI_NUM_BUFFERS && exi_phy_tx_pop(&data, &len, &token); n++) {
        int err = -1;
        if (s_connected && !stuck) {
            cyw43_thread_enter();
            err = cyw43_send_ethernet(&cyw43_state, CYW43_ITF_STA, len, data, false);
            cyw43_thread_exit();
            stuck = err == -CYW43_ETIMEDOUT;
        }
        if (err == 0) {
            s_stats.to_air++;
        } else {
            s_stats.to_air_fail++;
        }
        exi_phy_tx_done(token);
        rx_poll();
    }

    if (s_bba && time_reached(s_next_check)) {
        s_next_check = make_timeout_time_ms(POLL_MS);
        link_poll();
    }
}

bool net_bridge_connected(void)
{
    return s_connected;
}

int net_bridge_rssi(void)
{
    int32_t rssi = 0;
    if (!s_connected) {
        return 0;
    }
    cyw43_thread_enter();
    cyw43_wifi_get_rssi(&cyw43_state, &rssi);
    cyw43_thread_exit();
    return (int)rssi;
}

const char *net_bridge_state(void)
{
    return s_connected ? "connected to" : s_state == ST_IDLE ? "not started" : "trying";
}

const net_stats_t *net_bridge_stats(void)
{
    return &s_stats;
}
