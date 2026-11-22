/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * PWR settings codec: defaults, validation of the "pwr" section, JSON output, change detection,
 * reset, absent-family rejection, and the OTA output-setting gate. Pure: uses cJSON and the shared
 * pd_settings_codec readers, and performs no ESP I/O. The pd_ext_settings_* hooks in pwr_ext.c call
 * these functions at the stages named below.
 * Owner: PWR logic. Contract: phase3-contract.md section 7, DESIGN.md section 9.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

#include "pwr_types.h"

/** Sets s to the factory defaults of the "pwr" section. */
void pwr_settings_defaults(pwr_settings_t *s);
/**
 * BEFORE_HA stage: rejects the root members of the other family ("light", "source", "printer"), even when
 * null or empty. Does no I/O. Returns false and fills err on a rejected member.
 */
bool pwr_settings_reject_foreign(const cJSON *root, char *err, size_t err_len);
/**
 * AFTER_HA stage: applies the "pwr" member of a settings patch to s. The change is atomic: on any error s
 * stays unchanged. An absent member keeps s. Returns false and fills err on a rejected value.
 */
bool pwr_settings_patch(pwr_settings_t *s, const cJSON *root, bool load, char *err, size_t err_len);
/** Appends the "pwr" member to the settings document under construction. Returns false on allocation failure. */
bool pwr_settings_json(cJSON *root, const pwr_settings_t *s);
/** Returns PWR_CHG_POWER for differing non-Touch fields and PWR_CHG_TOUCH for a differing Touch preference. */
uint32_t pwr_settings_diff(const pwr_settings_t *a, const pwr_settings_t *b);
/** Fixes stored settings that the rules refuse. No documented migration exists, so it never changes s and returns false. */
bool pwr_settings_migrate(pwr_settings_t *s);
/** Resets the "pwr" section of s to defaults. */
void pwr_settings_reset(pwr_settings_t *s);
/**
 * Gate for a settings candidate during an OTA upload. Returns false and fills err when ota_active is true and
 * cand changes usb1_follow, auto_off, or relay_boot. Protection limits and other fields pass.
 */
bool pwr_settings_ota_admit(const pwr_settings_t *cur, const pwr_settings_t *cand, bool ota_active, char *err,
                            size_t err_len);
