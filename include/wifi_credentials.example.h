// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright (C) 2026 The GameCube Broadband Gateway authors
/*
 * Predefined Wi-Fi networks.
 *
 * Copy this file to wifi_credentials.h (same folder) and fill in your networks.
 * wifi_credentials.h is listed in .gitignore so the passwords stay local.
 *
 * One { "name", "password" } per network, up to 16. An empty password means an
 * open network, entries with an empty name are skipped. The networks are tried
 * from top to bottom, over and over, until one connects. Networks saved with
 * the "wifi add" console command come after these.
 *
 * Every line but the last ends with a backslash, and nothing may follow it.
 */
#pragma once

#define WIFI_NETWORKS            \
    { "", "" }, /* 1st choice */ \
    { "", "" }, /* 2nd choice */ \
    { "", "" }  /* 3rd choice */

/* The older form with a single network still works too:
 *   #define WIFI_SSID     "name"
 *   #define WIFI_PASSWORD "password"
 * If both are there, this one is tried before the list. */
