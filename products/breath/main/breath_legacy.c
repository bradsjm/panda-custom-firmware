/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Stock-compatible JSON translation of the Breath heater (system contract 6.2 and 6.4). Every function validates a
 * whole frame before it reports a change, keeps one canonical model, and owns no transport, task, or NVS access.
 * Stock scalar types and key names come from the pinned V1.0.4 UI fixture (docs/hardware-breath.md, "Stock
 * `/ws` wire evidence").
 * Owner: Breath product, Slice E. Contract: system contract 6.2 and 6.4; hardware-breath.md stock wire section.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "breath_legacy.h"

/** Writable stock settings members that this firmware serves. */
static const char *const k_writable_names[] = {
    "set_temp", "isrunning", "work_mode", "work_on",
};

/** Stock settings members whose write this firmware refuses without a side effect. */
static const char *const k_refused_names[] = {
    "filtertemp", "hotbedtemp", "filament_temp", "filament_timer", "filament_drying_mode",
    "language", "printer_type", "reset", "factory_reset",
};

/** Read-only stock status members. A write to one changes nothing and is not an error. */
static const char *const k_read_only_names[] = {
    "custom_temp", "custom_timer", "filament_button", "fw_version", "ptc_heater_status",
    "ptc_sensor_status", "warehouse_sensor_status", "remaining_seconds", "warehouse_temper",
};

/** Stocks mode numbers: 1 Auto, 2 On, 3 Dry. */
static const int k_stock_modes[] = {1, 2, 3};

/** Stores a formatted message and returns false. */
static bool fail(char *err, size_t err_len, const char *fmt, const char *text)
{
    if (err != NULL && err_len > 0) {
        snprintf(err, err_len, fmt, text);
    }
    return false;
}

/** Returns true when key is one of the count names. */
static bool name_in(const char *key, const char *const *names, size_t count)
{
    size_t i; /**< Table index. */

    for (i = 0; i < count; i++) {
        if (strcmp(key, names[i]) == 0) {
            return true;
        }
    }
    return false;
}

/** Returns true when item is a finite number. */
static bool is_number(const cJSON *item)
{
    return cJSON_IsNumber(item) && isfinite(item->valuedouble);
}

/** Reads one optional whole number in lo..hi. */
static bool read_int(const cJSON *obj, const char *name, int lo, int hi, int *dst, bool *found, char *err,
                     size_t err_len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, name); /* Member or NULL. */
    char detail[96];                                                /* Range text. */

    *found = false;
    if (item == NULL) {
        return true;
    }
    if (!is_number(item) || item->valuedouble < (double)lo || item->valuedouble > (double)hi ||
        (double)(int)item->valuedouble != item->valuedouble) {
        snprintf(detail, sizeof(detail), "%s must be a whole number from %d to %d", name, lo, hi);
        return fail(err, err_len, "%s", detail);
    }
    *dst = (int)item->valuedouble;
    *found = true;
    return true;
}

/** Reads one optional boolean member with the exact stock type. */
static bool read_bool(const cJSON *obj, const char *name, bool *dst, bool *found, char *err, size_t err_len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, name); /* Member or NULL. */
    char detail[80];                                                /* Message text. */

    *found = false;
    if (item == NULL) {
        return true;
    }
    if (!cJSON_IsBool(item)) {
        snprintf(detail, sizeof(detail), "%s must be true or false", name);
        return fail(err, err_len, "%s", detail);
    }
    *dst = cJSON_IsTrue(item);
    *found = true;
    return true;
}

/** Returns the settings object of a legacy frame, or NULL with err filled. */
static const cJSON *settings_object(const cJSON *root, char *err, size_t err_len)
{
    const cJSON *settings; /* "settings" member. */
    int roots = 0;         /* Number of root members. */
    const cJSON *member;   /* Iterated root member. */

    if (root == NULL || !cJSON_IsObject(root)) {
        fail(err, err_len, "%s", "legacy frame must be an object");
        return NULL;
    }
    settings = cJSON_GetObjectItemCaseSensitive(root, "settings");
    if (settings != NULL) {
        cJSON_ArrayForEach(member, root) {
            (void)member;
            roots++;
        }
        if (roots != 1) {
            fail(err, err_len, "%s", "legacy frame must hold exactly one root");
            return NULL;
        }
        if (!cJSON_IsObject(settings)) {
            fail(err, err_len, "%s", "settings must be an object");
            return NULL;
        }
        return settings;
    }
    /* A bare settings member object is accepted so a caller can validate one section before wrapping it. */
    return root;
}

/** Checks every member name and every value before anything is written. */
static bool validate_settings(const cJSON *settings, char *err, size_t err_len)
{
    const cJSON *member = NULL; /* Iterated member. */
    int value = 0;              /* Parsed integer. */
    bool found = false;         /* Integer was present. */
    bool enable = false;        /* Parsed work_on. */
    bool have_enable = false;   /* work_on was present. */
    char detail[128];           /* Unknown-member message. */

    cJSON_ArrayForEach(member, settings) {
        if (member->string == NULL) {
            return fail(err, err_len, "%s", "legacy settings member has no name");
        }
        if (name_in(member->string, k_read_only_names,
                    sizeof(k_read_only_names) / sizeof(k_read_only_names[0]))) {
            continue;
        }
        if (name_in(member->string, k_refused_names,
                    sizeof(k_refused_names) / sizeof(k_refused_names[0]))) {
            snprintf(detail, sizeof(detail), "legacy member \"%s\" is not supported", member->string);
            return fail(err, err_len, "%s", detail);
        }
        if (!name_in(member->string, k_writable_names,
                     sizeof(k_writable_names) / sizeof(k_writable_names[0]))) {
            snprintf(detail, sizeof(detail), "unknown writable legacy member \"%s\"", member->string);
            return fail(err, err_len, "%s", detail);
        }
    }
    if (!read_int(settings, "set_temp", 0, 60, &value, &found, err, err_len)) {
        return false;
    }
    if (!read_int(settings, "isrunning", 0, 1, &value, &found, err, err_len)) {
        return false;
    }
    (void)found;
    if (!read_int(settings, "work_mode", 1, 3, &value, &found, err, err_len)) {
        return false;
    }
    if (!read_bool(settings, "work_on", &enable, &have_enable, err, err_len)) {
        return false;
    }
    return true;
}

bool breath_legacy_settings_patch(const cJSON *root, breath_legacy_patch_t *patch, char *err, size_t err_len)
{
    const cJSON *settings; /* Settings object of the frame. */
    int value = 0;         /* Parsed integer. */
    bool found = false;    /* Member was present. */
    bool enable = false;   /* Parsed work_on. */
    bool have_enable;      /* work_on was present. */
    breath_legacy_patch_t next = {0}; /* Patch under construction. */

    if (patch == NULL) {
        return fail(err, err_len, "%s", "missing legacy patch destination");
    }
    settings = settings_object(root, err, err_len);
    if (settings == NULL) {
        *patch = (breath_legacy_patch_t){0};
        return false;
    }
    if (!validate_settings(settings, err, err_len)) {
        *patch = (breath_legacy_patch_t){0};
        return false;
    }
    if (!read_int(settings, "set_temp", 0, 60, &value, &found, err, err_len)) {
        *patch = (breath_legacy_patch_t){0};
        return false;
    }
    if (found) {
        next.target_c = value;
        next.have_target = true;
    }
    if (!read_bool(settings, "work_on", &enable, &have_enable, err, err_len)) {
        *patch = (breath_legacy_patch_t){0};
        return false;
    }
    if (have_enable) {
        next.enable = enable;
        next.have_enable = true;
    }
    if (!read_int(settings, "work_mode", 1, 3, &value, &found, err, err_len)) {
        *patch = (breath_legacy_patch_t){0};
        return false;
    }
    if (found) {
        next.mode = value == k_stock_modes[0] ? BREATH_MODE_AUTO
                    : value == k_stock_modes[1] ? BREATH_MODE_ON
                                                : BREATH_MODE_DRY;
        next.have_mode = true;
    }
    if (!read_int(settings, "isrunning", 0, 1, &value, &found, err, err_len)) {
        *patch = (breath_legacy_patch_t){0};
        return false;
    }
    if (found) {
        next.running = value != 0;
        next.have_running = true;
    }
    *patch = next;
    return true;
}

bool breath_legacy_mode_request(const breath_legacy_patch_t *patch, const breath_snapshot_t *snapshot,
                                breath_request_t *out)
{
    breath_request_t request; /* Request under construction. */

    if (patch == NULL || snapshot == NULL || out == NULL) {
        return false;
    }
    if (!patch->have_mode && !patch->have_enable) {
        return false;
    }
    /* A frame that turns work_on off while it starts drying contradicts itself: refuse it before any side effect. */
    if (patch->have_enable && !patch->enable && patch->have_running && patch->running) {
        return false;
    }
    request = (breath_request_t){0};
    request.cmd = BREATH_CMD_MODE;
    request.mode = patch->have_mode ? patch->mode : snapshot->selected;
    request.enable = patch->have_enable ? patch->enable : snapshot->enabled;
    *out = request;
    return true;
}

/** Adds one whole number member and reports allocation failure. */
static bool add_int(cJSON *obj, const char *name, int value)
{
    return cJSON_AddNumberToObject(obj, name, value) != NULL;
}

/** Returns the stock sensor status: 0 valid, 1 short, 2 open, 3 other fault. */
static int sensor_status(const breath_sensor_view_t *sensor)
{
    if (sensor->fault == BREATH_NTC_FAULT_SHORT) {
        return 1;
    }
    if (sensor->fault == BREATH_NTC_FAULT_OPEN) {
        return 2;
    }
    if (sensor->fault != BREATH_NTC_FAULT_NONE) {
        return 3;
    }
    return 0;
}

/** Returns the stock work_mode number of a snapshot. Stock has no off mode, so off keeps the selected mode. */
static int stock_work_mode(const breath_snapshot_t *snapshot)
{
    breath_mode_t mode = snapshot->enabled ? snapshot->mode : snapshot->selected; /* Mode stock should show. */

    if (mode == BREATH_MODE_DRY) {
        return 3;
    }
    if (mode == BREATH_MODE_ON) {
        return 2;
    }
    return 1;
}

/** Adds the persistent and read-only members of the stock settings snapshot. */
static bool add_settings(cJSON *root, const breath_settings_t *settings, const breath_snapshot_t *snapshot)
{
    cJSON *obj = cJSON_AddObjectToObject(root, "settings"); /* Stock settings section. */

    if (obj == NULL) {
        return false;
    }
    if (!add_int(obj, "set_temp", settings->target_c) || !add_int(obj, "filtertemp", settings->filter_trig_c) ||
        !add_int(obj, "hotbedtemp", settings->heat_trig_c) ||
        !add_int(obj, "filament_temp", settings->dry.custom_c) ||
        !add_int(obj, "filament_timer", settings->dry.custom_h) ||
        !add_int(obj, "filament_drying_mode", (int)settings->dry.preset + 1) ||
        !add_int(obj, "custom_temp", settings->dry.custom_c) ||
        !add_int(obj, "custom_timer", settings->dry.custom_h) ||
        !add_int(obj, "filament_button", (int)settings->dry.preset + 1) ||
        !add_int(obj, "work_mode", stock_work_mode(snapshot)) ||
        !cJSON_AddBoolToObject(obj, "work_on", snapshot->enabled) ||
        !add_int(obj, "isrunning", snapshot->dry.running ? 1 : 0) ||
        !add_int(obj, "printer_type", 1) || !add_int(obj, "remaining_seconds",
            snapshot->dry.have_left ? (int)snapshot->dry.left_s : 0) ||
        !add_int(obj, "ptc_sensor_status", sensor_status(&snapshot->element)) ||
        !add_int(obj, "warehouse_sensor_status", sensor_status(&snapshot->chamber))) {
        return false;
    }
    if (snapshot->chamber.valid &&
        cJSON_AddNumberToObject(obj, "warehouse_temper", (int)lround(snapshot->chamber.c)) == NULL) {
        return false;
    }
    if (snapshot->fault.latched &&
        cJSON_AddNumberToObject(obj, "ptc_heater_status", 1) == NULL) {
        return false;
    }
    return true;
}

bool breath_legacy_settings_json(cJSON *root, const breath_settings_t *settings, const breath_snapshot_t *snapshot)
{
    if (root == NULL || settings == NULL || snapshot == NULL) {
        return false;
    }
    return add_settings(root, settings, snapshot);
}

bool breath_legacy_settings_json_ex(cJSON *root, const breath_settings_t *settings, const breath_snapshot_t *snapshot,
                                    const char *language, const char *fw_version)
{
    cJSON *obj; /* Settings section. */

    if (root == NULL || settings == NULL || snapshot == NULL || language == NULL || fw_version == NULL) {
        return false;
    }
    if (!add_settings(root, settings, snapshot)) {
        return false;
    }
    obj = cJSON_GetObjectItemCaseSensitive(root, "settings");
    return obj != NULL && cJSON_AddStringToObject(obj, "language", language) != NULL &&
           cJSON_AddStringToObject(obj, "fw_version", fw_version) != NULL;
}

bool breath_legacy_status_json(cJSON *root, const breath_snapshot_t *snapshot)
{
    cJSON *settings; /* Live settings section. */

    if (root == NULL || snapshot == NULL) {
        return false;
    }
    settings = cJSON_AddObjectToObject(root, "settings");
    if (settings == NULL) {
        return false;
    }
    if (!add_int(settings, "work_mode", stock_work_mode(snapshot)) ||
        !cJSON_AddBoolToObject(settings, "work_on", snapshot->enabled) ||
        !add_int(settings, "isrunning", snapshot->dry.running ? 1 : 0) ||
        !add_int(settings, "remaining_seconds", snapshot->dry.have_left ? (int)snapshot->dry.left_s : 0) ||
        !add_int(settings, "ptc_sensor_status", sensor_status(&snapshot->element)) ||
        !add_int(settings, "warehouse_sensor_status", sensor_status(&snapshot->chamber))) {
        return false;
    }
    if (snapshot->chamber.valid &&
        cJSON_AddNumberToObject(settings, "warehouse_temper", (int)lround(snapshot->chamber.c)) == NULL) {
        return false;
    }
    if (snapshot->fault.latched && cJSON_AddNumberToObject(settings, "ptc_heater_status", 1) == NULL) {
        return false;
    }
    return true;
}

bool breath_legacy_unsupported_json(cJSON *root, const char *root_name)
{
    cJSON *response; /* Stock response envelope. */

    if (root == NULL || root_name == NULL) {
        return false;
    }
    response = cJSON_AddObjectToObject(root, "response");
    return response != NULL && cJSON_AddStringToObject(response, "type", root_name) != NULL &&
           cJSON_AddBoolToObject(response, "ok", false) != NULL;
}
