/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Host fakes of the boundaries that pwr_ha.c calls: the private Home Assistant helpers, the settings store, the owner
 * seams, and the shared state JSON helper. Every call is recorded so a test can assert the exact topic route, the
 * payload of a number, and that a press topic never reads the stored duration.
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_err.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_ha_internal.h"
#include "pwr_control.h"

/* ------------------------------------------------------------------------------------------ Home Assistant core fakes */

void host_log(const char *tag, const char *fmt, ...)
{
    (void)tag;
    (void)fmt;
}

void pd_ha_topic(char *out, size_t len, const char *suffix)
{
    snprintf(out, len, "panda_pwr/ps_pwr%s", suffix != NULL ? suffix : "");
}

void pd_ha_unique_id(char *out, size_t len, const char *capability)
{
    snprintf(out, len, "ps_pwr_%s", capability != NULL ? capability : "");
}

bool pd_ha_text_equals(const char *text, const char *word)
{
    size_t n; /* Word length. */

    if (text == NULL || word == NULL) {
        return false;
    }
    while (*text == ' ' || *text == '\t') {
        text++;
    }
    n = strlen(word);
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)text[i]) != tolower((unsigned char)word[i])) {
            return false;
        }
    }
    text += n;
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') {
        text++;
    }
    return *text == '\0';
}

bool pd_ha_add_str(cJSON *object, const char *key, const char *value)
{
    return cJSON_AddStringToObject(object, key, value) != NULL;
}

bool pd_ha_add_num(cJSON *object, const char *key, double value)
{
    return cJSON_AddNumberToObject(object, key, value) != NULL;
}

bool pd_ha_add_bool(cJSON *object, const char *key, bool value)
{
    return cJSON_AddBoolToObject(object, key, value) != NULL;
}

bool pd_ha_add_null(cJSON *object, const char *key)
{
    return cJSON_AddNullToObject(object, key) != NULL;
}

bool pd_ha_add_array(cJSON *object, const char *key, const char *const *values, size_t count)
{
    cJSON *array = cJSON_AddArrayToObject(object, key); /* New array. */

    if (array == NULL) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        cJSON *item = cJSON_CreateString(values[i]); /* New entry. */

        if (item == NULL || !cJSON_AddItemToArray(array, item)) {
            cJSON_Delete(item);
            return false;
        }
    }
    return true;
}

bool pd_ha_add_availability_entry(cJSON *list, const char *topic)
{
    cJSON *entry = cJSON_CreateObject(); /* New availability entry. */

    if (entry == NULL) {
        return false;
    }
    if (!pd_ha_add_str(entry, "topic", topic) || !cJSON_AddItemToArray(list, entry)) {
        cJSON_Delete(entry);
        return false;
    }
    return true;
}

unsigned fake_defer_flush_calls;
void pd_ha_defer_flush(void)
{
    fake_defer_flush_calls++;
}

bool pd_ha_publish(const char *topic, const char *payload, int qos, int retain)
{
    (void)topic;
    (void)payload;
    (void)qos;
    (void)retain;
    return true;
}

/* --------------------------------------------------------------------------------------------- settings store fakes */

char fake_settings_json[256];
size_t fake_settings_json_len;
bool fake_settings_persist;
uint32_t fake_settings_changed;
esp_err_t fake_settings_result = ESP_OK;
unsigned fake_settings_calls;
unsigned fake_settings_get_calls;
pd_settings_t fake_settings;

void pd_settings_get(pd_settings_t *out)
{
    fake_settings_get_calls++;
    *out = fake_settings;
}

esp_err_t pd_settings_apply_json(const char *json, size_t len, bool persist, uint32_t *changed_mask,
                                 char *error, size_t error_len)
{
    fake_settings_calls++;
    snprintf(fake_settings_json, sizeof(fake_settings_json), "%.*s", (int)(len < sizeof(fake_settings_json) ? len : sizeof(fake_settings_json) - 1), json);
    fake_settings_json_len = strlen(fake_settings_json);
    fake_settings_persist = persist;
    if (changed_mask != NULL) {
        *changed_mask = fake_settings_changed;
    }
    if (error != NULL && error_len > 0) {
        error[0] = '\0';
    }
    return fake_settings_result;
}

unsigned fake_activity_calls;
void pd_activity(void)
{
    fake_activity_calls++;
}

/* ------------------------------------------------------------------------------------------------- owner fakes */

pwr_snapshot_t fake_snapshot;

void pwr_control_snapshot(pwr_snapshot_t *out)
{
    *out = fake_snapshot;
}

pwr_result_t fake_cmd_results[8];
unsigned fake_cmd_result_count;
pwr_cmd_kind_t fake_cmd_kind[8];
pwr_cmd_source_t fake_cmd_source[8];
bool fake_cmd_on[8];
uint32_t fake_cmd_seconds[8];
bool fake_cmd_seconds_set[8];
unsigned fake_cmd_count;

pwr_result_t pwr_control_command(pwr_cmd_kind_t kind, pwr_cmd_source_t source, bool on, uint32_t seconds,
                                 bool have_seconds)
{
    pwr_result_t result = {200, PWR_REASON_OK}; /* Default accepted result. */
    unsigned i = fake_cmd_count;                /* Index of this call. */

    if (i < 8) {
        fake_cmd_kind[i] = kind;
        fake_cmd_source[i] = source;
        fake_cmd_on[i] = on;
        fake_cmd_seconds[i] = seconds;
        fake_cmd_seconds_set[i] = have_seconds;
    }
    fake_cmd_count++;
    if (i < fake_cmd_result_count) {
        result = fake_cmd_results[i];
    }
    return result;
}

pwr_result_t fake_emergency_result = {200, PWR_REASON_OK};
unsigned fake_emergency_calls;

pwr_result_t pwr_control_emergency(pwr_cmd_source_t source)
{
    (void)source;
    fake_emergency_calls++;
    return fake_emergency_result;
}

const char *pwr_result_text(pwr_result_t result)
{
    return result.status == 200u || result.status == 202u ? "" : "scripted refusal";
}

bool pwr_state_add_json(cJSON *root, const pwr_snapshot_t *snapshot)
{
    (void)snapshot;
    return cJSON_AddObjectToObject(root, "power") != NULL;
}
