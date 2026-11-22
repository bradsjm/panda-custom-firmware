/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Stock-compatible JSON translation of the Breath heater (system contract 6.2 and 6.4). It validates a whole frame
 * before any action and keeps one canonical model. No transport and no task here.
 * Owner: Breath product, Slice E. Contract: system contract 6.2, 6.4, 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

#include "breath_types.h"

/** One parsed legacy settings patch. */
typedef struct {
    bool have_target;   /**< target_c holds a requested shared target. */
    int target_c;       /**< Shared target in degrees C. */
    bool have_enable;   /**< work_on holds a value. */
    bool enable;        /**< Requested enabled state. */
    bool have_mode;     /**< work_mode holds a value. */
    breath_mode_t mode; /**< Requested mode. */
    bool have_running;  /**< isrunning holds a value. */
    bool running;       /**< Requested drying run state. */
} breath_legacy_patch_t;

/**
 * Validates one legacy root object and fills the patch. Returns false and writes a reason into err for an unknown
 * writable member, a malformed value, or a write to a stock member that this firmware refuses. A stub of Slice A
 * returns false.
 */
bool breath_legacy_settings_patch(const cJSON *root, breath_legacy_patch_t *patch, char *err, size_t err_len);
/**
 * Builds the one mode request of a stock settings patch. The mode is patch->mode when it holds a value, else the
 * selected mode of snapshot. The enabled state is patch->enable when it holds a value, else snapshot->enabled.
 * Returns false when patch, snapshot, or out is NULL, when the patch holds neither a mode nor an enabled state, or
 * when it asks for work_on false together with isrunning 1. A refused frame leaves out untouched and changes nothing.
 */
bool breath_legacy_mode_request(const breath_legacy_patch_t *patch, const breath_snapshot_t *snapshot,
                                breath_request_t *out);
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
 * Appends the stock response envelope for a root that this firmware does not serve (amendment L1):
 * {"response":{"type":"<root>","ok":false}}. Returns false on allocation failure.
 */
bool breath_legacy_unsupported_json(cJSON *root, const char *root_name);
