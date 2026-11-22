/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Stock-compatible JSON rendering of the Breath heater (system contract 6.2 and 6.4). It writes the stock settings
 * and status documents from the canonical settings record and the applied snapshot. Inbound parsing is in
 * breath_change.h. No transport and no task here.
 * Owner: Breath product. Contract: system contract 6.2, 6.4, 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

#include "pd.h"

#include "breath_types.h"

/** Appends one legacy settings snapshot to root. Returns false on allocation failure. */
bool breath_legacy_settings_json(cJSON *root, const breath_settings_t *settings, const breath_snapshot_t *snapshot);
/**
 * Appends the same settings snapshot and adds the core language and the running app version (amendment G-E3).
 * Appends nothing and returns false when an argument is NULL.
 */
bool breath_legacy_settings_json_ex(cJSON *root, const breath_settings_t *settings, const breath_snapshot_t *snapshot,
                                    const char *language, const char *fw_version);
/** Appends one legacy status root. Returns false on allocation failure. */
bool breath_legacy_status_json(cJSON *root, const breath_snapshot_t *snapshot);
/**
 * Appends the stock flat state keys of the Home Assistant state topic: the mode, the drying flags, the settings
 * values, the chamber reading, and the printer identity. Configuration comes only from settings, runtime values only
 * from the applied snapshot. Returns false on allocation failure.
 */
bool breath_legacy_ha_state_json(cJSON *root, const pd_settings_t *settings, const breath_snapshot_t *snapshot);
/**
 * Appends the stock response envelope for a root that this firmware does not serve (amendment L1):
 * {"response":{"type":"<root>","ok":false}}. Returns false on allocation failure.
 */
bool breath_legacy_unsupported_json(cJSON *root, const char *root_name);
