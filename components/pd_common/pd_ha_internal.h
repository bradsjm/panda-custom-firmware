/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Private helpers of the Home Assistant module that the extension Home Assistant code uses: the light extension in
 * this component and the power extension in products/pwr/main. Not part of the public interface. Owner: ha.
 * Implemented in pd_ha.c.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

/** Builds a base topic with the given suffix. */
void pd_ha_topic(char *out, size_t len, const char *suffix);
/** Copies the device identifier "<ha_id>_<MAC>" into out. The heater MAC is upper case. */
void pd_ha_device_id(char *out, size_t len);
/** Builds one component unique id. */
void pd_ha_unique_id(char *out, size_t len, const char *capability);
/** Compares a payload with a word after trimming spaces and ignoring case. */
bool pd_ha_text_equals(const char *text, const char *word);
/** Adds a string member to a JSON object and reports success. */
bool pd_ha_add_str(cJSON *object, const char *key, const char *value);
/** Adds a number member to a JSON object and reports success. */
bool pd_ha_add_num(cJSON *object, const char *key, double value);
/** Adds a boolean member to a JSON object and reports success. */
bool pd_ha_add_bool(cJSON *object, const char *key, bool value);
/** Adds a null member to a JSON object and reports success. */
bool pd_ha_add_null(cJSON *object, const char *key);
/** Adds an array of strings to a JSON object and reports success. */
bool pd_ha_add_array(cJSON *object, const char *key, const char *const *values, size_t count);
/** Adds one {"topic":"..."} availability entry to a list and reports success. */
bool pd_ha_add_availability_entry(cJSON *list, const char *topic);
/** Schedules the debounced settings flush two seconds from now. */
void pd_ha_defer_flush(void);
/** Publishes one payload on a full topic and reports success. Call it from the publisher task only. */
bool pd_ha_publish(const char *topic, const char *payload, int qos, int retain);
