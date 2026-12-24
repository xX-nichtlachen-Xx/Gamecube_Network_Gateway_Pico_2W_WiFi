// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright (C) 2026 The GameCube Broadband Gateway authors
/*
 * GameCube Broadband Adapter gateway for the Raspberry Pi Pico 2 W / Pico W.
 *
 * Core 0: Wi-Fi (CYW43 driver in the background IRQ), the USB console and
 *         the console -> Wi-Fi frame pump, in one polling loop.
 * Core 1: nothing but the EXI bus loop, from RAM, with interrupts off.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bba.h"
#include "config.h"
#include "exi_phy.h"
#include "hardware/clocks.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/vreg.h"
#include "hardware/watchdog.h"
#include "net_bridge.h"
#include "pico/bootrom.h"
#include "pico/cyw43_driver.h"
#include "pico/multicore.h"
#include "pico/stdio_usb.h"
#include "pico/stdlib.h"

/* Predefined networks (include/wifi_credentials.h). Optional: networks can
 * also be saved with the "wifi add" console command. */
#if __has_include("wifi_credentials.h")
#include "wifi_credentials.h"
#endif
#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD ""
#endif

static const net_cred_t g_predefined[] = {
#ifdef WIFI_SSID
    { WIFI_SSID, WIFI_PASSWORD },
#endif
#ifdef WIFI_NETWORKS
    WIFI_NETWORKS
#endif
#if !defined(WIFI_SSID) && !defined(WIFI_NETWORKS)
    { "", "" }
#endif
};
_Static_assert(count_of(g_predefined) + WIFI_MAX_STORED <= NET_MAX,
               "too many networks in wifi_credentials.h");

/* In plain SRAM: the TX DMA serves packet reads straight out of it. */
static bba_t g_bba __attribute__((aligned(4)));
static bool g_wifi_ok;
static uint32_t g_adapter_ms, g_wifi_ms; /* start-up times, for "status" */

/* ---- settings sector -------------------------------------------------------- */

#define CFG_FLASH_OFFSET (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)

typedef struct {
    uint32_t magic;
    char ssid[33];
    char pass[65];
    uint8_t pad[FLASH_PAGE_SIZE - 4 - 33 - 65 - 4];
    uint32_t sum;
} cfg_page_t;
_Static_assert(sizeof(cfg_page_t) == FLASH_PAGE_SIZE, "one flash page");
_Static_assert(WIFI_MAX_STORED * FLASH_PAGE_SIZE <= FLASH_SECTOR_SIZE, "one flash sector");

static uint32_t cfg_sum(const cfg_page_t *c)
{
    const uint8_t *p = (const uint8_t *)c;
    uint32_t s = 0x9e3779b9u;
    for (size_t i = 0; i < offsetof(cfg_page_t, sum); i++) {
        s = (s ^ p[i]) * 16777619u;
    }
    return s;
}

/* Append the saved networks to the list. */
static void cfg_load(void)
{
    const cfg_page_t *c = (const cfg_page_t *)(XIP_BASE + CFG_FLASH_OFFSET);
    for (int i = 0; i < WIFI_MAX_STORED; i++, c++) {
        if (c->magic == CFG_FLASH_MAGIC && c->sum == cfg_sum(c) && !c->ssid[32] && !c->pass[64]) {
            net_bridge_add(c->ssid, c->pass, true);
        }
    }
}

/* Replace one sector. `len` is a multiple of the page size. */
static bool flash_write(uint32_t offset, const void *data, size_t len)
{
    /* Core 1 must not run anything from flash while it is being erased:
     * park it in its RAM spin loop. Core 0's interrupts (Wi-Fi, USB) also
     * go off for the ~50 ms this takes. */
    exi_phy_pause(true);
    uint32_t irq = save_and_disable_interrupts();
    flash_range_erase(offset, FLASH_SECTOR_SIZE);
    flash_range_program(offset, (const uint8_t *)data, len);
    restore_interrupts(irq);
    exi_phy_pause(false);
    return !memcmp((const void *)(XIP_BASE + offset), data, len);
}

/* ---- remembered MAC address -------------------------------------------------
 * Only the Wi-Fi chip knows its MAC address, and it takes a while to start. The
 * address is kept in the sector before the networks, so that from the second
 * start on the adapter can answer the console before the Wi-Fi chip is up. */

#define MAC_FLASH_OFFSET (CFG_FLASH_OFFSET - FLASH_SECTOR_SIZE)

typedef struct {
    uint32_t magic;
    uint8_t mac[6];
    uint8_t inv[6]; /* the complement, as a check */
} mac_rec_t;

static bool mac_load(uint8_t mac[6])
{
    const mac_rec_t *r = (const mac_rec_t *)(XIP_BASE + MAC_FLASH_OFFSET);
    if (r->magic != MAC_FLASH_MAGIC) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        if ((r->mac[i] ^ r->inv[i]) != 0xff) {
            return false;
        }
    }
    memcpy(mac, r->mac, 6);
    return true;
}

static bool mac_save(const uint8_t mac[6])
{
    static union {
        mac_rec_t rec;
        uint8_t page[FLASH_PAGE_SIZE];
    } u;
    memset(&u, 0xff, sizeof(u));
    u.rec.magic = MAC_FLASH_MAGIC;
    for (int i = 0; i < 6; i++) {
        u.rec.mac[i] = mac[i];
        u.rec.inv[i] = (uint8_t)~mac[i];
    }
    return flash_write(MAC_FLASH_OFFSET, &u, sizeof(u));
}

static void __attribute__((noreturn, unused)) reboot(void)
{
    exi_phy_pause(true); /* release the bus pins first */
    watchdog_reboot(0, 0, 0);
    for (;;) {
        tight_loop_contents();
    }
}

/* ---- console ---------------------------------------------------------------- */

#if ENABLE_CONSOLE

/* Write the "stored" entries of the list to the flash. */
static void cfg_save(void)
{
    static cfg_page_t page[WIFI_MAX_STORED];
    int n = 0;
    memset(page, 0xff, sizeof(page)); /* unused pages stay erased */
    for (int i = 0; i < net_bridge_count() && n < WIFI_MAX_STORED; i++) {
        const net_entry_t *e = net_bridge_entry(i);
        if (e->stored) {
            cfg_page_t *c = &page[n++];
            memset(c, 0, sizeof(*c));
            c->magic = CFG_FLASH_MAGIC;
            memcpy(c->ssid, e->cred.ssid, sizeof(c->ssid));
            memcpy(c->pass, e->cred.pass, sizeof(c->pass));
            c->sum = cfg_sum(c);
        }
    }

    bool ok = flash_write(CFG_FLASH_OFFSET, page, sizeof(page));
    printf(ok ? "Saved.\n" : "Writing to the flash FAILED, the change is lost on restart.\n");
}

static void print_status(void)
{
    uint8_t mac[6];
    net_bridge_get_mac(mac);
    const bba_stats_t *b = &g_bba.stats;
    const net_stats_t *n = net_bridge_stats();
    printf("Console MAC   %02x:%02x:%02x:%02x:%02x:%02x\n", mac[0], mac[1], mac[2], mac[3],
           mac[4], mac[5]);
    if (!g_wifi_ok) {
        printf("Wi-Fi         chip did not start (is this a Pico W / Pico 2 W?)\n");
    } else if (!net_bridge_count()) {
        printf("Wi-Fi         no networks: fill in include/wifi_credentials.h, "
               "or type wifi add <ssid> <password>\n");
    } else {
        int cur = net_bridge_current();
        printf("Wi-Fi         %s \"%s\" (%d of %d)", net_bridge_state(),
               net_bridge_entry(cur)->cred.ssid, cur + 1, net_bridge_count());
        if (net_bridge_connected()) {
            printf(", %d dBm", net_bridge_rssi());
        }
        printf(", %u drop-outs\n", (unsigned)n->disconnects);
    }
    printf("Start-up      adapter ready after %u ms, Wi-Fi chip after %u ms\n",
           (unsigned)g_adapter_ms, (unsigned)g_wifi_ms);
    printf("CPU clock     %u MHz\n", (unsigned)exi_phy_cycles_per_us());
    printf("Adapter       receiver %s, interrupt line %s\n",
           (g_bba.mem[BBA_NCRA] & BBA_NCRA_SR) ? "on" : "off (console has not started it)",
           bba_irq_asserted(&g_bba) ? "asserted" : "idle");
    printf("To console    %u delivered, %u filtered, %u ring full, %u ring invalid (of %u from Wi-Fi)\n",
           (unsigned)b->rx_frames, (unsigned)b->rx_filtered, (unsigned)b->rx_ring_full,
           (unsigned)b->rx_ring_bad, (unsigned)n->from_air);
    printf("              %u had to wait for room in the ring, %u dropped (queue full)\n",
           (unsigned)n->from_air_held, (unsigned)n->from_air_drop);
    printf("From console  %u sent, %u dropped by adapter, %u failed on Wi-Fi\n",
           (unsigned)n->to_air, (unsigned)b->tx_dropped, (unsigned)n->to_air_fail);
    printf("              console had to wait %u times for Wi-Fi\n", (unsigned)b->tx_waits);
}

#if ENABLE_BUS_STATS
static unsigned ns(uint32_t cycles)
{
    return (unsigned)((uint64_t)cycles * 1000u / exi_phy_cycles_per_us());
}

static void print_bus(void)
{
    const exi_stats_t *s = exi_phy_stats();
    printf("Frames        %u (%u reads, %u writes, %u short)\n",
           (unsigned)(s->frames + s->unlogged),
           (unsigned)s->reads, (unsigned)s->writes, (unsigned)s->short_frames);
    printf("Not logged    %u (too many at once; late reads are counted all the same)\n",
           (unsigned)s->unlogged);
    printf("Late reads    %u   <- must be 0, otherwise the console got garbage\n",
           (unsigned)s->late_reads);
    printf("Merged frames %u   <- must be 0, two accesses were taken for one\n",
           (unsigned)s->merged);
    printf("Early reads   %u   (reply queued while the header was still coming in)\n",
           (unsigned)s->early_reads);
    printf("Errors        write timeout %u, write overrun %u, tx no buffer %u, tx queue full %u\n",
           (unsigned)s->rx_timeouts, (unsigned)s->rx_overruns, (unsigned)s->tx_nobuf,
           (unsigned)s->tx_queue_full);
    if (s->reads) {
        printf("Reply set-up  min %u ns, avg %u ns, max %u ns\n", ns(s->arm_min),
               ns((uint32_t)(s->arm_sum / s->reads)), ns(s->arm_max));
        printf("Lead          at worst %d header clocks to spare (negative = late)\n",
               (int)s->lead_min);
    }
    if (s->gap_min != UINT32_MAX) {
        printf("Console gap   min %u ns, max %u ns (header end -> first data clock)\n",
               ns(s->gap_min), ns(s->gap_max));
        printf("Gap histogram ");
        for (int i = 0; i < EXI_GAP_BUCKETS; i++) {
            if (exi_gap_bucket_ns[i]) {
                printf("<=%u:%u  ", (unsigned)exi_gap_bucket_ns[i], (unsigned)s->gap_hist[i]);
            } else {
                printf("more:%u\n", (unsigned)s->gap_hist[i]);
            }
        }
    }
}

/* The registers that decide what the adapter does. */
static void print_regs(void)
{
    const uint8_t *m = g_bba.mem;
    printf("NCRA %02x  NCRB %02x  IMR %02x  IR %02x  NWAYC %02x  NWAYS %02x  MISC %02x\n",
           m[BBA_NCRA], m[BBA_NCRB], m[BBA_IMR], m[BBA_IR], m[BBA_NWAYC], m[BBA_NWAYS],
           m[BBA_MISC]);
    printf("BP %02x%02x  RHBP %02x%02x  RWP %02x%02x  RRP %02x%02x\n", m[BBA_BP + 1], m[BBA_BP],
           m[BBA_RHBP + 1], m[BBA_RHBP], m[BBA_RWP + 1], m[BBA_RWP], m[BBA_RRP + 1], m[BBA_RRP]);
    printf("PAR %02x:%02x:%02x:%02x:%02x:%02x  MAR %02x %02x %02x %02x %02x %02x %02x %02x\n",
           m[BBA_PAR0], m[BBA_PAR0 + 1], m[BBA_PAR0 + 2], m[BBA_PAR0 + 3], m[BBA_PAR0 + 4],
           m[BBA_PAR0 + 5], m[BBA_MAR0], m[BBA_MAR0 + 1], m[BBA_MAR0 + 2], m[BBA_MAR0 + 3],
           m[BBA_MAR0 + 4], m[BBA_MAR0 + 5], m[BBA_MAR0 + 6], m[BBA_MAR0 + 7]);
    printf("EXI interrupt mask %02x  status %02x\n", g_bba.exi[BBA_CMD_IRQ_MASK][0],
           g_bba.exi[BBA_CMD_IRQ_STAT][0]);
}

static void print_log(exi_log_t which)
{
    static exi_log_entry_t log[EXI_LOG_LEN];
    static const char *const name[] = {"frames", "set-up writes", "late reads and the frames before"};
    int n = exi_phy_log_read(log, EXI_LOG_LEN, which);
    printf("Last %d %s (oldest first), now %u ms:\n", n, name[which],
           (unsigned)to_ms_since_boot(get_absolute_time()));
    for (int i = 0; i < n; i++) {
        const exi_log_entry_t *e = &log[i];
        if (e->flags & EXI_LOG_SHORT) {
            printf("  ??  %02x %02x %02x %02x  (short frame)\n", e->hdr[0], e->hdr[1], e->hdr[2],
                   e->hdr[3]);
            continue;
        }
        bool mx = e->flags & EXI_LOG_MX;
        unsigned addr = mx ? bba_hdr_mx_addr(e->hdr) : (e->hdr[0] & 0x3fu);
        printf("  %8u ms %6ux", (unsigned)e->time_ms, (unsigned)e->count);
        printf("  %s %s %03x = %02x", (e->flags & EXI_LOG_WRITE) ? "WR" : "RD", mx ? "mac" : "exi", addr,
               e->val);
        if (e->flags & EXI_LOG_WRITE) {
            printf("  %u data bytes", e->len > (mx ? 4u : 2u) ? (unsigned)(e->len - (mx ? 4 : 2)) : 0u);
        } else {
            printf("  reply queued in %u ns, %d clocks early%s%s", ns(e->arm_cycles), (int)e->lead,
                   (e->flags & EXI_LOG_DMA) ? " (dma)" : "",
                   (e->flags & EXI_LOG_LATE) ? "  ** LATE **" : "");
        }
        if (e->gap_cycles) {
            printf("  gap %u ns", ns(e->gap_cycles));
        }
        printf("\n");
    }
}
#endif /* ENABLE_BUS_STATS */

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) {
        *--e = '\0';
    }
    return s;
}

static void wifi_list(void)
{
    int n = net_bridge_count();
    if (!n) {
        printf("No networks. Type: wifi add <ssid> <password>\n");
    }
    for (int i = 0; i < n; i++) {
        const net_entry_t *e = net_bridge_entry(i);
        bool cur = i == net_bridge_current();
        printf("%c %2d  %-32s  %-10s  %-4s  %s\n", cur ? '*' : ' ', i + 1, e->cred.ssid,
               e->stored ? "saved" : "predefined", e->cred.pass[0] ? "WPA2" : "open",
               cur ? (net_bridge_connected() ? "connected" : "trying now") : e->result);
    }
}

static void wifi_add(char *rest)
{
    char *ssid = rest, *pass;
    if (*rest == '"') {
        ssid = rest + 1;
        pass = strchr(ssid, '"');
        if (!pass) {
            printf("Missing closing quote.\n");
            return;
        }
    } else {
        pass = rest + strcspn(rest, " \t");
    }
    if (*pass) {
        *pass++ = '\0';
    }
    pass = trim(pass);
    size_t plen = strlen(pass);
    if (!*ssid || strlen(ssid) > 32) {
        printf("Usage: wifi add <ssid> <password>   (SSID: 1 to 32 characters)\n");
        return;
    }
    if (plen && (plen < 8 || plen > 63)) {
        printf("A Wi-Fi password has 8 to 63 characters (none for an open network).\n");
        return;
    }

    int stored = 0, i;
    for (i = 0; i < net_bridge_count(); i++) {
        const net_entry_t *e = net_bridge_entry(i);
        if (e->stored && !strcmp(e->cred.ssid, ssid)) {
            break; /* known: new password */
        }
        stored += e->stored;
    }
    if (i < net_bridge_count()) {
        net_bridge_set_pass(i, pass);
    } else if (stored >= WIFI_MAX_STORED || !net_bridge_add(ssid, pass, true)) {
        printf("The list is full. Remove one first: wifi del <number>\n");
        return;
    }
    cfg_save();
    printf("\"%s\" is number %d. To switch to it now: wifi use %d\n", ssid, i + 1, i + 1);
}

/* "3" -> index 2, or -1 with a message. */
static int wifi_number(const char *s)
{
    char *end;
    long n = strtol(s, &end, 10);
    if (end == s || *end || n < 1 || n > net_bridge_count()) {
        printf("Give a number from the list (type wifi).\n");
        return -1;
    }
    return (int)n - 1;
}

static void cmd_wifi(char *rest)
{
    rest = trim(rest);
    char *arg = rest + strcspn(rest, " \t");
    if (*arg) {
        *arg++ = '\0';
    }
    arg = trim(arg);

    if (!g_wifi_ok) {
        printf("The Wi-Fi chip did not start.\n");
    } else if (!*rest || !strcmp(rest, "list")) {
        wifi_list();
    } else if (!strcmp(rest, "add")) {
        wifi_add(arg);
    } else if (!strcmp(rest, "del")) {
        int i = wifi_number(arg);
        if (i >= 0 && !net_bridge_entry(i)->stored) {
            printf("That one is predefined: remove it in include/wifi_credentials.h and reflash.\n");
        } else if (i >= 0) {
            net_bridge_remove(i);
            cfg_save();
        }
    } else if (!strcmp(rest, "use")) {
        int i = wifi_number(arg);
        if (i >= 0) {
            net_bridge_use(i);
            printf("Switching to \"%s\".\n", net_bridge_entry(i)->cred.ssid);
        }
    } else {
        printf("Usage: wifi | wifi add <ssid> <password> | wifi del <number> | wifi use <number>\n");
    }
}

static void handle_line(char *line)
{
    line = trim(line);
    if (!*line) {
        return;
    }
    if (!strcmp(line, "help") || !strcmp(line, "?")) {
        printf("status                  network and adapter state\n");
#if ENABLE_BUS_STATS
        printf("bus                     EXI bus counters and timing margins\n");
        printf("log                     the last EXI frames, decoded\n");
        printf("setup                   the last writes that set the adapter up\n");
        printf("late                    the last late reads, each after the frame before it\n");
        printf("regs                    the adapter's main registers\n");
        printf("clear                   reset the bus counters\n");
#endif
        printf("wifi                    list the networks, in the order they are tried\n");
        printf("wifi add <ssid> <pass>  save a network, or its new password\n");
        printf("                        (SSIDs with spaces: wifi add \"my net\" password)\n");
        printf("wifi del <number>       forget a saved network\n");
        printf("wifi use <number>       switch to a network now\n");
        printf("reboot\n");
        printf("bootsel                 restart into the USB drive for flashing\n");
    } else if (!strcmp(line, "status")) {
        print_status();
#if ENABLE_BUS_STATS
    } else if (!strcmp(line, "bus")) {
        print_bus();
    } else if (!strcmp(line, "log")) {
        print_log(EXI_LOG_ALL);
    } else if (!strcmp(line, "setup")) {
        print_log(EXI_LOG_SETUP);
    } else if (!strcmp(line, "late")) {
        print_log(EXI_LOG_LATE_READS);
    } else if (!strcmp(line, "regs")) {
        print_regs();
    } else if (!strcmp(line, "clear")) {
        exi_phy_stats_reset();
#else
    } else if (!strcmp(line, "bus") || !strcmp(line, "log") || !strcmp(line, "clear")) {
        printf("Not in this build (ENABLE_BUS_STATS is 0 in include/config.h).\n");
#endif
    } else if (!strcmp(line, "reboot")) {
        reboot();
    } else if (!strcmp(line, "bootsel")) {
        exi_phy_pause(true);
        rom_reset_usb_boot(0, 0);
    } else if (!strcmp(line, "wifi") || !strncmp(line, "wifi ", 5)) {
        cmd_wifi(line + 4);
    } else {
        printf("Unknown command. Type help.\n");
    }
}

static void console_poll(void)
{
    static char line[128];
    static size_t n;
    int c;
    while ((c = getchar_timeout_us(0)) >= 0) {
        if (c == '\n' || c == '\r') {
            line[n] = '\0';
            if (n) {
                printf("\n");
            }
            handle_line(line);
            n = 0;
        } else if (n < sizeof(line) - 1) {
            line[n++] = (char)c;
            putchar(c); /* local echo */
        }
    }
}

#define say(...) printf(__VA_ARGS__)
#else
#define say(...) ((void)0)
#endif /* ENABLE_CONSOLE */

/* ---- start-up --------------------------------------------------------------- */

static void core1_main(void)
{
    exi_phy_run(); /* never returns */
}

/* The console port answers from here on. */
static void adapter_start(const uint8_t mac[6])
{
    bba_init(&g_bba, mac, exi_phy_tx_hook, NULL);
    g_bba.rx_hold_us = NET_RX_REUSE_US;
    multicore_launch_core1(core1_main);
    g_adapter_ms = to_ms_since_boot(get_absolute_time());
}

int main(void)
{
    /* Overclock first: everything below derives its timing from clk_sys. */
    vreg_set_voltage(EXI_VREG_VOLTAGE);
    busy_wait_us(1000);
    set_sys_clock_khz(EXI_SYS_CLOCK_KHZ, true);

    /* The Wi-Fi chip's SPI is clocked from clk_sys too, and stops working
     * above ~50 MHz. Keep it near 31 MHz, as at the stock clock. */
    uint32_t div = (clock_get_hz(clk_sys) + 2 * 40000000u - 1) / (2 * 40000000u);
    cyw43_set_pio_clkdiv_int_frac8(div < 2 ? 2 : div, 0);

#if ENABLE_CONSOLE
    stdio_init_all();
#endif

    /* Bus resources before Wi-Fi: the EXI PHY takes all of PIO0. */
    exi_phy_init(&g_bba);

    /* Powered by the console, the Pico starts together with it, and software
     * looks for the adapter only once. So do not wait for the Wi-Fi chip if
     * its MAC address is known: the console sees an unplugged cable so far. */
    uint8_t mac[6] = {0}, saved[6];
    bool have_mac = mac_load(saved);
    if (have_mac) {
        adapter_start(saved);
    }

    g_wifi_ok = net_bridge_init();
    g_wifi_ms = to_ms_since_boot(get_absolute_time());
    if (g_wifi_ok) {
        net_bridge_get_mac(mac);
        if (!have_mac || memcmp(mac, saved, 6)) {
            /* First start, or a flash image from another board. */
            if (mac_save(mac) && have_mac) {
                reboot(); /* the console was given the wrong address */
            }
        }
    }
    if (!have_mac) {
        adapter_start(mac);
    }

    /* The networks from wifi_credentials.h first, then the saved ones. */
    for (size_t i = 0; i < count_of(g_predefined); i++) {
        net_bridge_add(g_predefined[i].ssid, g_predefined[i].pass, false);
    }
    cfg_load();

    if (g_wifi_ok) {
        net_bridge_start(&g_bba);
    }

#if ENABLE_CONSOLE
    /* Give a terminal a moment to attach before the banner. */
    absolute_time_t banner = make_timeout_time_ms(1500);
    bool shown = false;
#endif
    for (;;) {
        net_bridge_poll();
        if (ENABLE_BUS_STATS) {
            exi_phy_stats_poll();
        }
#if ENABLE_CONSOLE
        if (!shown && (stdio_usb_connected() || time_reached(banner))) {
            shown = true;
            say("\nGameCube Broadband Adapter gateway (%s)\n", GCBBA_BOARD);
            print_status();
            say("Type help for commands.\n");
        }
        console_poll();
#endif
    }
}
