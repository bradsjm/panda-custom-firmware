/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * One parsed and validated change request for every Breath protocol. The native, stock /ws, and Home Assistant
 * parsers fill the same breath_change_t; the settings builder and the owner request builder read only that struct.
 * The unit is pure: it reads the copied snapshot for the enabled default and calls no module.
 * Owner: Breath product. Contract: contract.md sections 6.2, 7.2, and 7.3.
 */
#include "breath_change.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/** Returns true when the document holds exactly one occurrence of each allowed name and no other name. */
static bool keys_exact(const cJSON *root, const char *const allowed[], size_t count, char *error, size_t error_len)
{
    const cJSON *item; /* Member under test. */

    if (!cJSON_IsObject(root)) {
        snprintf(error, error_len, "the command must be a JSON object");
        return false;
    }
    for (item = root->child; item != NULL; item = item->next) {
        size_t matched = 0;      /* Allowed names that match. */
        unsigned occurrences = 0; /* Occurrences of this name. */
        const cJSON *scan;       /* Duplicate scan. */
        size_t i;                /* Allowed-name index. */

        if (item->string == NULL) {
            snprintf(error, error_len, "unknown argument");
            return false;
        }
        for (i = 0; i < count; i++) {
            if (strcmp(item->string, allowed[i]) == 0) {
                matched++;
            }
        }
        if (matched == 0) {
            snprintf(error, error_len, "unknown argument '%s'", item->string);
            return false;
        }
        for (scan = root->child; scan != NULL; scan = scan->next) {
            if (scan->string != NULL && strcmp(scan->string, item->string) == 0) {
                occurrences++;
            }
        }
        if (occurrences > 1u) {
            snprintf(error, error_len, "duplicate argument '%s'", item->string);
            return false;
        }
    }
    return true;
}

/** Returns true when the object holds a duplicate member name or a nameless member. */
static bool duplicate_member(const cJSON *object)
{
    const cJSON *a; /* Outer member. */
    const cJSON *b; /* Inner member. */

    if (object == NULL) {
        return false;
    }
    for (a = object->child; a != NULL; a = a->next) {
        if (a->string == NULL) {
            return true;
        }
        for (b = a->next; b != NULL; b = b->next) {
            if (b->string != NULL && strcmp(a->string, b->string) == 0) {
                return true;
            }
        }
    }
    return false;
}

/** Reads a required boolean argument. */
static bool read_bool(const cJSON *root, const char *name, bool *out, char *error, size_t error_len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name); /* Member under test. */

    if (item == NULL) {
        snprintf(error, error_len, "%s is required", name);
        return false;
    }
    if (!cJSON_IsBool(item)) {
        snprintf(error, error_len, "%s must be a boolean", name);
        return false;
    }
    *out = cJSON_IsTrue(item);
    return true;
}

/** Reads one optional whole number. Range checks belong to the settings codec. */
static bool read_whole(const cJSON *root, const char *name, int lo, int hi, int *out, bool *found, char *error,
                       size_t error_len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name); /* Member under test. */
    double value;                                                     /* Numeric value. */

    *found = false;
    if (item == NULL) {
        return true;
    }
    if (!cJSON_IsNumber(item)) {
        snprintf(error, error_len, "%s must be a whole number", name);
        return false;
    }
    value = item->valuedouble;
    if (!isfinite(value) || value != floor(value) || value < (double)lo || value > (double)hi) {
        snprintf(error, error_len, "%s must be a whole number from %d to %d", name, lo, hi);
        return false;
    }
    *out = (int)value;
    *found = true;
    return true;
}

/** Reads one ON or OFF value that may be a string or a boolean. */
static bool read_on_off(const cJSON *root, const char *name, bool *out, bool *found, char *error, size_t error_len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name); /* Member under test. */

    *found = false;
    if (item == NULL) {
        return true;
    }
    if (cJSON_IsBool(item)) {
        *out = cJSON_IsTrue(item);
    } else if (cJSON_IsString(item) && item->valuestring != NULL &&
               (strcmp(item->valuestring, "ON") == 0 || strcmp(item->valuestring, "OFF") == 0)) {
        *out = strcmp(item->valuestring, "ON") == 0;
    } else {
        snprintf(error, error_len, "%s must be ON, OFF, true, or false", name);
        return false;
    }
    *found = true;
    return true;
}

/** Returns true when name is one of the refused stock settings members. */
static bool stock_member_refused(const char *name)
{
    static const char *const refused[] = {"language", "printer_type", "reset", "factory_reset"};

    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
        if (strcmp(name, refused[i]) == 0) {
            return true;
        }
    }
    return false;
}

/** Returns true when name is a read-only stock settings member. */
static bool stock_member_read_only(const char *name)
{
    static const char *const read_only[] = {
        "custom_temp", "custom_timer", "filament_button", "fw_version", "ptc_heater_status",
        "ptc_sensor_status", "warehouse_sensor_status", "remaining_seconds", "warehouse_temper",
    };

    for (size_t i = 0; i < sizeof(read_only) / sizeof(read_only[0]); i++) {
        if (strcmp(name, read_only[i]) == 0) {
            return true;
        }
    }
    return false;
}

bool breath_change_native(const char *name, const cJSON *root, breath_change_t *out, char *err, size_t err_len,
                          bool *known)
{
    const cJSON *mode;  /* Mode member. */
    const cJSON *rearm; /* Rearm member. */
    bool on = false;    /* Parsed boolean. */
    char error[96] = ""; /* Parse error. */

    if (known != NULL) {
        *known = false;
    }
    if (name == NULL || out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (strcmp(name, "heater_mode") == 0) {
        static const char *const allowed[] = {"cmd", "mode", "rearm"};

        if (known != NULL) {
            *known = true;
        }
        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            goto bad;
        }
        mode = cJSON_GetObjectItemCaseSensitive(root, "mode");
        if (!cJSON_IsString(mode) || mode->valuestring == NULL) {
            snprintf(error, sizeof(error), "%s", "mode must be a string");
            goto bad;
        }
        if (strcmp(mode->valuestring, "auto") == 0) {
            out->have_mode = true;
            out->mode = BREATH_MODE_AUTO;
            out->have_enable = true;
            out->enable = true;
        } else if (strcmp(mode->valuestring, "on") == 0) {
            out->have_mode = true;
            out->mode = BREATH_MODE_ON;
            out->have_enable = true;
            out->enable = true;
        } else if (strcmp(mode->valuestring, "dry") == 0) {
            out->have_mode = true;
            out->mode = BREATH_MODE_DRY;
            out->have_enable = true;
            out->enable = true;
        } else if (strcmp(mode->valuestring, "off") == 0) {
            out->have_enable = true;
            out->enable = false;
        } else {
            snprintf(error, sizeof(error), "%s", "mode must be auto, on, dry, or off");
            goto bad;
        }
        rearm = cJSON_GetObjectItemCaseSensitive(root, "rearm");
        if (rearm != NULL && !cJSON_IsBool(rearm)) {
            snprintf(error, sizeof(error), "%s", "rearm must be a boolean");
            goto bad;
        }
        out->rearm = cJSON_IsTrue(rearm);
        return true;
    }
    if (strcmp(name, "heater_sensor_map") == 0) {
        static const char *const allowed[] = {"cmd", "element_gpio"}; /**< Only the hardware assignment. */

        if (known != NULL) {
            *known = true;
        }
        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error)) ||
            !read_whole(root, "element_gpio", 0, 1, &out->element_gpio, &out->have_element_gpio, error, sizeof(error))) {
            goto bad;
        }
        if (!out->have_element_gpio) {
            snprintf(error, sizeof(error), "element_gpio is required");
            goto bad;
        }
        return true;
    }
    if (strcmp(name, "heater_enable") == 0) {
        static const char *const allowed[] = {"cmd", "on"};

        if (known != NULL) {
            *known = true;
        }
        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error)) ||
            !read_bool(root, "on", &on, error, sizeof(error))) {
            goto bad;
        }
        out->have_enable = true;
        out->enable = on;
        return true;
    }
    if (strcmp(name, "drying_start") == 0 || strcmp(name, "drying_stop") == 0 ||
        strcmp(name, "filter_reset") == 0) {
        static const char *const allowed[] = {"cmd"};

        if (known != NULL) {
            *known = true;
        }
        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            goto bad;
        }
        if (strcmp(name, "filter_reset") == 0) {
            out->filter_reset = true;
        } else {
            out->have_running = true;
            out->running = strcmp(name, "drying_start") == 0;
        }
        return true;
    }
    return false;

bad:
    memset(out, 0, sizeof(*out));
    if (err != NULL && err_len > 0) {
        snprintf(err, err_len, "%s", error);
    }
    return false;
}

bool breath_change_stock_ws(const cJSON *root, breath_change_t *out, char *err, size_t err_len, bool *refused)
{
    const cJSON *settings; /* Settings object. */
    const cJSON *item;     /* Iterated member. */
    int value = 0;         /* Parsed integer. */
    bool found = false;    /* Member was present. */
    bool on = false;       /* Parsed boolean. */
    char error[96] = "";   /* Parse error. */

    if (refused != NULL) {
        *refused = false;
    }
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (root == NULL || !cJSON_IsObject(root)) {
        return false;
    }
    settings = cJSON_GetObjectItemCaseSensitive(root, "settings");
    if (!cJSON_IsObject(settings) || root->child == NULL || root->child != settings || settings->next != NULL ||
        duplicate_member(settings)) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    cJSON_ArrayForEach(item, settings) {
        if (item->string == NULL) {
            memset(out, 0, sizeof(*out));
            return false;
        }
        if (stock_member_read_only(item->string)) {
            continue;
        }
        if (stock_member_refused(item->string)) {
            if (refused != NULL) {
                *refused = true;
            }
            memset(out, 0, sizeof(*out));
            return false;
        }
        if (strcmp(item->string, "set_temp") == 0) {
            if (!read_whole(settings, "set_temp", 0, 1000, &value, &found, error, sizeof(error))) {
                goto bad;
            }
            out->have_target = true;
            out->target_c = value;
        } else if (strcmp(item->string, "filtertemp") == 0) {
            if (!read_whole(settings, "filtertemp", 0, 1000, &value, &found, error, sizeof(error))) {
                goto bad;
            }
            out->have_filter_trig = true;
            out->filter_trig_c = value;
        } else if (strcmp(item->string, "hotbedtemp") == 0) {
            if (!read_whole(settings, "hotbedtemp", 0, 1000, &value, &found, error, sizeof(error))) {
                goto bad;
            }
            out->have_heat_trig = true;
            out->heat_trig_c = value;
        } else if (strcmp(item->string, "filament_temp") == 0) {
            if (!read_whole(settings, "filament_temp", 0, 1000, &value, &found, error, sizeof(error))) {
                goto bad;
            }
            out->have_custom_c = true;
            out->custom_c = value;
        } else if (strcmp(item->string, "filament_timer") == 0) {
            if (!read_whole(settings, "filament_timer", 0, 1000, &value, &found, error, sizeof(error))) {
                goto bad;
            }
            out->have_custom_h = true;
            out->custom_h = value;
        } else if (strcmp(item->string, "filament_drying_mode") == 0) {
            if (!read_whole(settings, "filament_drying_mode", 1, 3, &value, &found, error, sizeof(error))) {
                goto bad;
            }
            out->have_preset = true;
            out->preset = (breath_dry_preset_t)(value - 1);
        } else if (strcmp(item->string, "work_mode") == 0) {
            if (!read_whole(settings, "work_mode", 1, 3, &value, &found, error, sizeof(error))) {
                goto bad;
            }
            out->have_mode = true;
            out->mode = value == 1 ? BREATH_MODE_AUTO : value == 2 ? BREATH_MODE_ON : BREATH_MODE_DRY;
        } else if (strcmp(item->string, "work_on") == 0) {
            if (!read_on_off(settings, "work_on", &on, &found, error, sizeof(error))) {
                goto bad;
            }
            out->have_enable = true;
            out->enable = on;
        } else if (strcmp(item->string, "isrunning") == 0) {
            if (!read_whole(settings, "isrunning", 0, 1, &value, &found, error, sizeof(error))) {
                goto bad;
            }
            out->have_running = true;
            out->running = value != 0;
        } else {
            memset(out, 0, sizeof(*out));
            return false;
        }
    }
    return true;

bad:
    memset(out, 0, sizeof(*out));
    if (err != NULL && err_len > 0) {
        snprintf(err, err_len, "%s", error);
    }
    return false;
}

bool breath_change_stock_ha(const cJSON *root, breath_change_t *out, char *err, size_t err_len)
{
    const cJSON *item;   /* Iterated member. */
    int value = 0;       /* Parsed integer. */
    bool found = false;  /* Member was present. */
    bool on = false;     /* Parsed switch value. */
    char error[96] = ""; /* Parse error. */

    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (root == NULL || !cJSON_IsObject(root) || duplicate_member(root)) {
        return false;
    }
    cJSON_ArrayForEach(item, root) {
        if (item->string == NULL) {
            memset(out, 0, sizeof(*out));
            return false;
        }
        if (strcmp(item->string, "work_on") == 0 || strcmp(item->string, "drying_running") == 0) {
            if (!read_on_off(root, item->string, &on, &found, error, sizeof(error))) {
                goto bad;
            }
            if (item->string[0] == 'w') {
                out->have_enable = true;
                out->enable = on;
            } else {
                out->have_running = true;
                out->running = on;
            }
        } else if (strcmp(item->string, "mode") == 0) {
            if (!cJSON_IsString(item) || item->valuestring == NULL) {
                snprintf(error, sizeof(error), "%s", "mode must be a string");
                goto bad;
            }
            if (strcmp(item->valuestring, "auto mode") == 0) {
                out->have_mode = true;
                out->mode = BREATH_MODE_AUTO;
            } else if (strcmp(item->valuestring, "power on") == 0) {
                out->have_mode = true;
                out->mode = BREATH_MODE_ON;
            } else if (strcmp(item->valuestring, "filament drying") == 0) {
                out->have_mode = true;
                out->mode = BREATH_MODE_DRY;
            } else {
                snprintf(error, sizeof(error), "%s", "mode must be auto mode, power on, or filament drying");
                goto bad;
            }
        } else if (strcmp(item->string, "filament_drying_mode") == 0) {
            if (!cJSON_IsString(item) || item->valuestring == NULL) {
                snprintf(error, sizeof(error), "%s", "filament_drying_mode must be a string");
                goto bad;
            }
            if (strcmp(item->valuestring, "pla") == 0) {
                out->preset = BREATH_DRY_PLA;
            } else if (strcmp(item->valuestring, "petg") == 0) {
                out->preset = BREATH_DRY_PETG;
            } else if (strcmp(item->valuestring, "custom") == 0) {
                out->preset = BREATH_DRY_CUSTOM;
            } else {
                snprintf(error, sizeof(error), "%s", "filament_drying_mode must be pla, petg, or custom");
                goto bad;
            }
            out->have_preset = true;
        } else if (strcmp(item->string, "target_temp") == 0 || strcmp(item->string, "filter_temp") == 0 ||
                   strcmp(item->string, "heater_temp") == 0 || strcmp(item->string, "custom_temp") == 0 ||
                   strcmp(item->string, "custom_timer") == 0 || strcmp(item->string, "filter_life_h") == 0 ||
                   strcmp(item->string, "purge_s") == 0) {
            if (!read_whole(root, item->string, 0, 100000, &value, &found, error, sizeof(error))) {
                goto bad;
            }
            if (strcmp(item->string, "target_temp") == 0) {
                out->have_target = true;
                out->target_c = value;
            } else if (strcmp(item->string, "filter_temp") == 0) {
                out->have_filter_trig = true;
                out->filter_trig_c = value;
            } else if (strcmp(item->string, "heater_temp") == 0) {
                out->have_heat_trig = true;
                out->heat_trig_c = value;
            } else if (strcmp(item->string, "custom_temp") == 0) {
                out->have_custom_c = true;
                out->custom_c = value;
            } else if (strcmp(item->string, "custom_timer") == 0) {
                out->have_custom_h = true;
                out->custom_h = value;
            } else if (strcmp(item->string, "filter_life_h") == 0) {
                out->have_filter_life = true;
                out->filter_life_h = value;
            } else {
                out->have_purge = true;
                out->purge_s = value;
            }
        } else if (strcmp(item->string, "filter_reset") == 0) {
            if (!cJSON_IsTrue(item)) {
                snprintf(error, sizeof(error), "%s", "filter_reset must be true");
                goto bad;
            }
            out->filter_reset = true;
        } else {
            memset(out, 0, sizeof(*out));
            return false;
        }
    }
    return true;

bad:
    memset(out, 0, sizeof(*out));
    if (err != NULL && err_len > 0) {
        snprintf(err, err_len, "%s", error);
    }
    return false;
}

bool breath_change_has_settings(const breath_change_t *change)
{
    return change != NULL &&
           (change->have_target || change->have_filter_trig || change->have_heat_trig || change->have_preset ||
            change->have_custom_c || change->have_custom_h || change->have_purge || change->have_filter_life);
}

/** Writes one refusal that names the member, the accepted range, and the whole-number rule. */
static bool range_error(char *err, size_t err_len, const char *name, int lo, int hi)
{
    if (err != NULL && err_len > 0) {
        snprintf(err, err_len, "%s must be a whole number from %d to %d", name, lo, hi);
    }
    return false;
}

bool breath_change_apply_settings(const breath_change_t *change, breath_settings_t *settings, char *err,
                                  size_t err_len)
{
    if (change == NULL || settings == NULL) {
        return false;
    }
    /* Every member is checked before any is written, so a refusal changes nothing. */
    if (change->have_target && (change->target_c < BREATH_TARGET_MIN_C || change->target_c > BREATH_TARGET_MAX_C)) {
        return range_error(err, err_len, "target_c", BREATH_TARGET_MIN_C, BREATH_TARGET_MAX_C);
    }
    if (change->have_filter_trig &&
        (change->filter_trig_c < BREATH_TRIGGER_MIN_C || change->filter_trig_c > BREATH_TRIGGER_MAX_C)) {
        return range_error(err, err_len, "filter_trig_c", BREATH_TRIGGER_MIN_C, BREATH_TRIGGER_MAX_C);
    }
    if (change->have_heat_trig &&
        (change->heat_trig_c < BREATH_TRIGGER_MIN_C || change->heat_trig_c > BREATH_TRIGGER_MAX_C)) {
        return range_error(err, err_len, "heat_trig_c", BREATH_TRIGGER_MIN_C, BREATH_TRIGGER_MAX_C);
    }
    if (change->have_preset && ((int)change->preset < (int)BREATH_DRY_PLA || (int)change->preset > (int)BREATH_DRY_CUSTOM)) {
        return range_error(err, err_len, "preset", (int)BREATH_DRY_PLA, (int)BREATH_DRY_CUSTOM);
    }
    if (change->have_custom_c &&
        (change->custom_c < BREATH_DRY_CUSTOM_MIN_C || change->custom_c > BREATH_DRY_CUSTOM_MAX_C)) {
        return range_error(err, err_len, "custom_c", BREATH_DRY_CUSTOM_MIN_C, BREATH_DRY_CUSTOM_MAX_C);
    }
    if (change->have_custom_h &&
        (change->custom_h < BREATH_DRY_CUSTOM_MIN_H || change->custom_h > BREATH_DRY_CUSTOM_MAX_H)) {
        return range_error(err, err_len, "custom_h", BREATH_DRY_CUSTOM_MIN_H, BREATH_DRY_CUSTOM_MAX_H);
    }
    if (change->have_purge && (change->purge_s < BREATH_PURGE_MIN_S || change->purge_s > BREATH_PURGE_MAX_S)) {
        return range_error(err, err_len, "purge_s", BREATH_PURGE_MIN_S, BREATH_PURGE_MAX_S);
    }
    if (change->have_filter_life &&
        (change->filter_life_h < BREATH_FILTER_LIFE_MIN_H || change->filter_life_h > BREATH_FILTER_LIFE_MAX_H)) {
        return range_error(err, err_len, "filter_life_h", BREATH_FILTER_LIFE_MIN_H, BREATH_FILTER_LIFE_MAX_H);
    }
    if (change->have_target) {
        settings->target_c = (int8_t)change->target_c;
    }
    if (change->have_filter_trig) {
        settings->filter_trig_c = (int8_t)change->filter_trig_c;
    }
    if (change->have_heat_trig) {
        settings->heat_trig_c = (int8_t)change->heat_trig_c;
    }
    if (change->have_preset) {
        settings->dry.preset = change->preset;
    }
    if (change->have_custom_c) {
        settings->dry.custom_c = (int8_t)change->custom_c;
    }
    if (change->have_custom_h) {
        settings->dry.custom_h = (uint8_t)change->custom_h;
    }
    if (change->have_purge) {
        settings->purge_s = (uint16_t)change->purge_s;
    }
    if (change->have_filter_life) {
        settings->filter_life_h = (uint16_t)change->filter_life_h;
    }
    return true;
}

bool breath_change_requests(const breath_change_t *change, const breath_snapshot_t *snapshot, breath_request_t out[3],
                            size_t *count, char *err, size_t err_len)
{
    size_t n = 0; /* Requests built. */

    if (change == NULL || snapshot == NULL || out == NULL || count == NULL) {
        return false;
    }
    *count = 0;
    if (change->have_element_gpio && (change->element_gpio < 0 || change->element_gpio > 1)) {
        return range_error(err, err_len, "element_gpio", 0, 1);
    }
    if ((change->filter_reset || change->have_element_gpio) &&
        ((change->filter_reset && change->have_element_gpio) || breath_change_has_settings(change) ||
         change->have_mode || change->have_enable || change->have_running || change->rearm)) {
        if (err != NULL && err_len > 0) {
            snprintf(err, err_len, "%s cannot be combined with other changes",
                     change->have_element_gpio ? "heater_sensor_map" : "filter_reset");
        }
        return false;
    }
    if (change->have_enable && !change->enable && change->have_running && change->running) {
        if (err != NULL && err_len > 0) {
            snprintf(err, err_len, "%s", "work_on false with drying start is not supported");
        }
        return false;
    }
    if (change->have_mode) {
        out[n] = (breath_request_t){0};
        out[n].cmd = BREATH_CMD_MODE;
        out[n].mode = change->mode;
        out[n].enable = change->have_enable ? change->enable : snapshot->enabled;
        out[n].rearm = change->rearm;
        n++;
    } else if (change->have_enable) {
        out[n] = (breath_request_t){0};
        out[n].cmd = BREATH_CMD_ENABLE;
        out[n].enable = change->enable;
        n++;
    }
    if (change->have_running) {
        out[n] = (breath_request_t){0};
        out[n].cmd = change->running ? BREATH_CMD_DRYING_START : BREATH_CMD_DRYING_STOP;
        n++;
    }
    if (change->filter_reset) {
        out[n] = (breath_request_t){0};
        out[n].cmd = BREATH_CMD_FILTER_RESET;
        n++;
    }
    *count = n;
    return true;
}
