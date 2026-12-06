/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Stock-compatible JSON rendering of the Breath heater (system contract 6.2 and 6.4). The functions write the stock
 * settings and status documents from the canonical settings record and the applied snapshot. Inbound frames are
 * parsed by breath_change.c, so this unit owns no parser, transport, task, or NVS access. Stock key names come from
 * the pinned V1.0.4 UI fixture (docs/hardware-breath.md, "Stock `/ws` wire evidence").
 * Owner: Breath product. Contract: system contract 6.2 and 6.4; hardware-breath.md stock wire section.
 */
#include <math.h>

#include "breath_legacy.h"

#include "breath_printer.h"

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

bool breath_legacy_ha_state_json(cJSON *root, const pd_settings_t *settings, const breath_snapshot_t *snapshot)
{
    breath_mode_t mode; /* Effective mode. */

    if (root == NULL || settings == NULL || snapshot == NULL) {
        return false;
    }
    mode = snapshot->enabled ? snapshot->mode : snapshot->selected;
    if (!cJSON_AddBoolToObject(root, "work_on", snapshot->enabled) ||
        !cJSON_AddStringToObject(root, "mode", mode == BREATH_MODE_ON ? "power on"
                                               : mode == BREATH_MODE_DRY ? "filament drying"
                                                                         : "auto mode") ||
        !cJSON_AddStringToObject(root, "filament_drying_mode",
                                 settings->heater.dry.preset == BREATH_DRY_PETG ? "petg"
                                 : settings->heater.dry.preset == BREATH_DRY_CUSTOM ? "custom"
                                                                                    : "pla") ||
        !add_int(root, "target_temp", settings->heater.target_c) ||
        !add_int(root, "filter_temp", settings->heater.filter_trig_c) ||
        !add_int(root, "heater_temp", settings->heater.heat_trig_c) ||
        !add_int(root, "custom_temp", settings->heater.dry.custom_c) ||
        !add_int(root, "custom_timer", settings->heater.dry.custom_h) ||
        !cJSON_AddBoolToObject(root, "drying_running", snapshot->dry.running) ||
        !add_int(root, "drying_remaining_min", snapshot->dry.have_left ? (int)(snapshot->dry.left_s / 60u) : 0) ||
        !add_int(root, "printer_bind", breath_printer_bound(settings) ? 1 : 0) ||
        !cJSON_AddStringToObject(root, "printer_sn", settings->printer.pr_serial) ||
        !cJSON_AddStringToObject(root, "printer_ip", settings->printer.pr_ip) ||
        !cJSON_AddStringToObject(root, "printer_name", settings->printer.pr_name) ||
        !add_int(root, "filter_life_h", settings->heater.filter_life_h) ||
        !add_int(root, "purge_s", settings->heater.purge_s)) {
        return false;
    }
    if (snapshot->chamber.valid) {
        /* The sensor resolution is 0.1 °C, so more digits are noise. */
        return cJSON_AddNumberToObject(root, "chamber_temp", round(snapshot->chamber.c * 10.0) / 10.0) != NULL;
    }
    return cJSON_AddNullToObject(root, "chamber_temp") != NULL;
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
