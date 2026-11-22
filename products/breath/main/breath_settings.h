/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Heater settings codec and defaults of the Breath extension (system contract 7.1). The core owns the settings
 * record; this unit validates and serializes only the "heater" member and reads the shared printer section.
 * Owner: Breath product, Slice E. Contract: system contract 7.1, 6.2, 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

#include "breath_types.h"

/** Current schema version of the heater settings member. */
#define BREATH_SETTINGS_VERSION 1

/** Fills the heater settings with the defaults of system contract 2.2 and 7.1. */
void breath_settings_defaults(breath_settings_t *settings);
/** Clamps and fixes values that the rules refuse. Returns true when a value changed. */
bool breath_settings_migrate(breath_settings_t *settings);
/**
 * Validates one native "heater" patch object and applies it to candidate. The whole object is checked before any
 * change. Returns false and writes a reason into err for a malformed type, a non-finite number, a value out of range,
 * or a change of the stored session_h.
 */
bool breath_settings_patch(breath_settings_t *candidate, const cJSON *root, char *err, size_t err_len);
/**
 * Validates one stored "heater" record and applies it to candidate. It uses the same rules, but accepts and installs
 * a stored session_h in 1-24 so an old record loads. A value out of that range is still refused as a corrupt record.
 * The installed session_h is never used by the control logic.
 */
bool breath_settings_patch_load(breath_settings_t *candidate, const cJSON *root, char *err, size_t err_len);
/** Appends the "heater" settings member to root. Returns false on allocation failure. */
bool breath_settings_json(cJSON *root, const breath_settings_t *settings);
/** Returns the heater settings change bits in which a and b differ. */
uint32_t breath_settings_diff(const breath_settings_t *a, const breath_settings_t *b);
