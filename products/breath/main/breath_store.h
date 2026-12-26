/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Synchronous NVS adapter of the Breath filter record (namespace "breath", key "filter"), the operating-state record
 * (key "state"), sensor assignment (key "element_gpio"), and the Home Assistant discovery migration flag (key "ha_mig"). The owner task calls the filter
 * functions and loads the state at start; the state saver task saves the state; the Home Assistant publisher task
 * calls the migration flag. There is no worker, queue, cache, or completion ticket. The old
 * keys "latch" and "faults" are never read or erased. No other module opens the namespace, and "app_nvs" is never
 * opened here.
 * Owner: Breath product, Slice D. Contract: system contract 7.2 and 10.2.
 */
#pragma once

#include "esp_err.h"

#include "breath_persist.h"

/** Loads the element pin at boot. Missing calibration uses GPIO0; read failures return UINT8_MAX. */
uint8_t breath_store_element_gpio(void);
/** Commits the physical assignment while the heater and blower are off. */
esp_err_t breath_store_save_element_gpio(uint8_t gpio);
/**
 * Reads and decodes the filter record. Returns ESP_OK with the decoded 25-byte record, ESP_ERR_NVS_NOT_FOUND when
 * the key is absent, or the read or decode error. The namespace is closed on every path.
 */
esp_err_t breath_store_load_filter(breath_filter_record_t *out);
/**
 * Encodes and commits the filter record with nvs_set_blob plus nvs_commit. Returns the first error, so a set
 * without a durable commit is a failure. A failed save leaves the old stored record in place.
 */
esp_err_t breath_store_save_filter(const breath_filter_record_t *record);
/**
 * Reads and decodes the operating-state record. Returns ESP_OK with the decoded record, ESP_ERR_NVS_NOT_FOUND when the
 * key or the namespace is absent, ESP_ERR_INVALID_STATE when the record does not decode, or the read error.
 */
esp_err_t breath_store_load_state(breath_state_record_t *out);
/** Encodes and commits the operating-state record. Returns the first error; a failed save keeps the old record. */
esp_err_t breath_store_save_state(const breath_state_record_t *record);
/**
 * Returns true when the Home Assistant discovery migration completed on this device. A read error returns false, so
 * the migration runs again on the next connection.
 */
bool breath_store_ha_migrated(void);
/** Commits the Home Assistant discovery migration flag. Returns the first NVS error. */
esp_err_t breath_store_set_ha_migrated(void);
