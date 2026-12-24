// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright (C) 2026 The GameCube Broadband Gateway authors
/*
 * Wi-Fi side of the gateway: a transparent layer-2 bridge between the BBA
 * model and the access point, on the Pico W's CYW43439.
 *
 * The console is given the Wi-Fi chip's own station MAC address as its
 * Ethernet address. Every frame the console sends therefore already carries
 * the one source address the access point accepts from this station, and
 * everything the access point delivers to this station is meant for the
 * console. No NAT and no IP stack are involved (lwIP is not even linked): the
 * GameCube does its own DHCP against your router and sits on the LAN like any
 * other device.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "bba.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    volatile uint32_t to_air;      /* frames console -> Wi-Fi */
    volatile uint32_t to_air_fail; /* Wi-Fi refused the frame or link down */
    volatile uint32_t from_air;    /* frames Wi-Fi -> console (before filtering) */
    volatile uint32_t from_air_held; /* of these, had to wait in the queue */
    volatile uint32_t from_air_drop; /* of these, dropped: the queue was full */
    volatile uint32_t disconnects;
} net_stats_t;

/* Bring up the Wi-Fi chip (no connection yet). Call after exi_phy_init(),
 * so the driver's PIO program lands on PIO1. */
bool net_bridge_init(void);

/* The address the console will use (the Wi-Fi station MAC). */
void net_bridge_get_mac(uint8_t mac[6]);

/* ---- network list -----------------------------------------------------------
 * Networks are tried from first to last, over and over, until one connects.
 * After a drop-out the same network gets a few more chances before the search
 * moves on: a different network usually means a different IP address, which a
 * running game does not survive. All of this is core 0 main loop only. */

#define NET_MAX 24

typedef struct {
    char ssid[33];
    char pass[65]; /* empty = open network */
} net_cred_t;

typedef struct {
    net_cred_t cred;
    bool stored;        /* from the flash (else from wifi_credentials.h) */
    const char *result; /* how the last attempt ended, for display */
} net_entry_t;

/* Append a network. False if the list is full or the SSID is empty. */
bool net_bridge_add(const char *ssid, const char *pass, bool stored);
/* Remove entry i. If it is the one in use, the search starts over. */
void net_bridge_remove(int i);
/* Change the password of entry i, for the next attempt. */
void net_bridge_set_pass(int i, const char *pass);
/* Leave the current network and go to entry i now. */
void net_bridge_use(int i);

int net_bridge_count(void);
const net_entry_t *net_bridge_entry(int i);
int net_bridge_current(void); /* entry in use or being tried, -1 = none */

/* Start working through the list. Networks may still be added later. */
void net_bridge_start(bba_t *bba);

/* Move frames from the console to the air and look after the link. Call
 * continuously from the core 0 main loop. */
void net_bridge_poll(void);

bool net_bridge_connected(void);
int net_bridge_rssi(void);
const char *net_bridge_state(void);
const net_stats_t *net_bridge_stats(void);

#ifdef __cplusplus
}
#endif
