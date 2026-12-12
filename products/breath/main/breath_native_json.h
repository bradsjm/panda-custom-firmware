/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure JSON serializers of the Breath native API: the heater and printer state members, one graph history page,
 * and the fault list. They take the applied snapshot and copied records; no module lock, no ESP-IDF call, and no
 * settings read. The web and extension layers only order the calls.
 * Owner: Breath product. Contract: system contract 7 and 8, UI contract 2.0, 4.2, and 7.4, amendments U8 and U9.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

#include "pd.h"

#include "breath_history.h"
#include "breath_persist.h"
#include "breath_types.h"

/** Appends the heater member of the state document (UI contract 2.0). Returns false on allocation failure. */
bool breath_native_heater_json(cJSON *root, const breath_settings_t *settings, const breath_snapshot_t *snap);

/**
 * Appends the printer member of the heater state document: the light printer members and the heater additions
 * (UI contract 2.0). settings supplies the bound printer identity, printer the shared snapshot, and relay the
 * sharing status. now_us times the report age. Returns false on allocation failure.
 */
bool breath_native_printer_json(cJSON *root, const pd_settings_t *settings, const breath_snapshot_t *snap,
                                const pd_printer_snapshot_t *printer, const pd_relay_status_t *relay,
                                int64_t now_us);

/** Writes one complete graph page with temperatures in degrees or null for gaps. Returns its byte length,
 * excluding the NUL, or zero on failure. The caller must not send an incomplete page. */
size_t breath_native_history_json(char *json, size_t capacity, const breath_history_page_t *page);

/**
 * Appends the fault list document of GET /api/heater/faults (UI contract 7.4). boot_id comes from the live
 * snapshot; the entries come from the stored record, newest first. Returns false on allocation failure.
 */
bool breath_native_faults_json(cJSON *root, const breath_faults_record_t *record, const breath_snapshot_t *snap);
