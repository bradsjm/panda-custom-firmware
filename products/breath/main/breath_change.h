/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * One validated change request from every protocol: native POST /api/command, stock /ws settings roots, and Home
 * Assistant /command documents. The unit parses and types each protocol into one breath_change_t, builds the one
 * settings patch, and returns the owner requests in a fixed order. It performs no write itself and calls no module.
 * Owner: Breath product. Contract: contract.md sections 6.2, 7.2, and 7.3.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

#include "breath_types.h"

/* breath_change_t is declared in breath_types.h because one owner request carries the whole change. */

/**
 * Parses one native command. known is true for a name of this firmware; an unknown name returns false with *known
 * false and no error. A malformed member returns false with an error. out is cleared first.
 */
bool breath_change_native(const char *name, const cJSON *root, breath_change_t *out, char *err, size_t err_len,
                          bool *known);
/**
 * Parses one stock /ws {"settings":{...}} root. refused is true for a stock member that this firmware refuses
 * (language, printer_type, reset, factory_reset); a read-only member is ignored. Returns false for any other
 * member, a malformed value, or a frame that is not exactly one settings object.
 */
bool breath_change_stock_ws(const cJSON *root, breath_change_t *out, char *err, size_t err_len, bool *refused);
/**
 * Parses one Home Assistant /command object. Strings may be ON or OFF where a switch is expected. Returns false for
 * an unknown member, a malformed value, or a mode word that is not auto mode, power on, or filament drying.
 */
bool breath_change_stock_ha(const cJSON *root, breath_change_t *out, char *err, size_t err_len);
/** Returns true when the change holds at least one settings member. */
bool breath_change_has_settings(const breath_change_t *change);
/**
 * Applies the present settings members of one change to a heater settings record. Every member is checked before any
 * is written, so a refusal leaves the record unchanged. Returns false and writes "<name> must be a whole number from
 * <lo> to <hi>" for a member outside its range. err may be NULL.
 */
bool breath_change_apply_settings(const breath_change_t *change, breath_settings_t *settings, char *err,
                                  size_t err_len);
/**
 * Builds the owner requests in this order: one mode or enable request, then one drying start or stop request. A
 * filter reset is refused when it shares the change with any other settings or runtime member, so it always builds
 * alone. Returns false and writes an error for a refused combination. Range checks stay in the settings codec.
 */
bool breath_change_requests(const breath_change_t *change, const breath_snapshot_t *snapshot, breath_request_t out[3],
                            size_t *count, char *err, size_t err_len);
