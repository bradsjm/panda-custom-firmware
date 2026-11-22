/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Internal header of the SSDP part of the printer module (pd_ssdp.c).
 * The datagram parser itself is pure and lives in pd_bambu_parse.h (pd_bp_ssdp_parse).
 * Other modules must not include this file. Use pd.h.
 */
#pragma once

#include <stddef.h>
#include "pd.h"

/** Most printers the heard list keeps. */
#define PD_SSDP_MAX_FOUND 8
/** Length of one scan in seconds. */
#define PD_SSDP_SCAN_S 6

/** Starts the SSDP task (listener, address follower, and scans). Call once. */
esp_err_t pd_ssdp_start(void);
/** Starts a 6 s scan with search probes. Returns ESP_OK when one is already running. */
esp_err_t pd_ssdp_scan_start(void);
/**
 * Copies up to max printers heard in the last 180 s, including those heard before the scan. *busy is true while a
 * scan runs. Returns the count copied.
 */
size_t pd_ssdp_scan_results(pd_found_printer_t *out, size_t max, bool *busy);
