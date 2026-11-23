/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Heater settings codec of the Breath extension (system contract 7.1). It owns the defaults, the load-time
 * migration, the strict native patch validation, the tolerant stored-record load, the "heater" settings member,
 * and the change mask. The core settings
 * record and the HTTP body limit stay in the core; this unit never touches NVS or a task.
 * Owner: Breath product, Slice E. Contract: system contract 7.1 and 6.2; API.md "Native settings member".
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "breath_settings.h"

/** Settings change bit of a heater field, the PD_CHG_HEATER value of components/pd_common/pd.h:163. */
#define BREATH_CHG_HEATER 0x100u

/** Default class table of system contract 2.2, in breath_material_class_t order. */
static const breath_class_policy_t k_class_defaults[BREATH_MATERIAL_CLASS_COUNT] = {
    {.heat = false, .target_c = 35}, /* PLA */
    {.heat = false, .target_c = 40}, /* PETG */
    {.heat = false, .target_c = 35}, /* TPU */
    {.heat = true, .target_c = 45},  /* ABS */
    {.heat = true, .target_c = 45},  /* ASA */
    {.heat = true, .target_c = 55},  /* PC */
    {.heat = true, .target_c = 50},  /* PA */
    {.heat = false, .target_c = 40}, /* Other */
};

/** Writable and read-only member names of one heater settings object, in serialization order. */
static const char *const k_settings_members[] = {
    "version", "target_c", "filter_trig_c", "heat_trig_c", "dry",        "classes",
    "purge_s", "filter_life_h", "off_chamber_c", "off_element_c",
};

/** Member names of the "dry" object. */
static const char *const k_dry_members[] = {"preset", "custom_c", "custom_h"};

/**
 * Compares two heater settings by field. Struct padding is never compared, so two records that hold the same values
 * compare equal whatever their padding bytes are.
 */
static bool settings_equal(const breath_settings_t *a, const breath_settings_t *b)
{
    uint8_t i; /* Class index. */

    if (a->version != b->version || a->target_c != b->target_c || a->filter_trig_c != b->filter_trig_c ||
        a->heat_trig_c != b->heat_trig_c || a->dry.preset != b->dry.preset || a->dry.custom_c != b->dry.custom_c ||
        a->dry.custom_h != b->dry.custom_h || a->purge_s != b->purge_s || a->filter_life_h != b->filter_life_h ||
        a->off_chamber_c != b->off_chamber_c || a->off_element_c != b->off_element_c) {
        return false;
    }
    for (i = 0; i < BREATH_MATERIAL_CLASS_COUNT; i++) {
        if (a->classes[i].heat != b->classes[i].heat || a->classes[i].target_c != b->classes[i].target_c) {
            return false;
        }
    }
    return true;
}

/** Member names of one class policy object. */
static const char *const k_class_members[] = {"heat", "target_c"};

/** Drying preset names, in breath_dry_preset_t order. */
static const char *const k_dry_names[] = {"pla", "petg", "custom"};

/** Stores a formatted validation message and returns false. */
static bool bad(char *err, size_t err_len, const char *fmt, const char *name)
{
    if (err != NULL && err_len > 0) {
        snprintf(err, err_len, fmt, name);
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

/**
 * Reads one optional whole number in lo..hi. Sets *found and applies it to *dst. Refuses fractions, strings,
 * booleans, null, and non-finite values.
 */
static bool read_int(const cJSON *obj, const char *name, int lo, int hi, int *dst, bool *found, char *err,
                     size_t err_len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, name); /* Member or NULL. */
    char detail[64];                                                /* Range text for the message. */

    *found = false;
    if (item == NULL) {
        return true;
    }
    if (!is_number(item) || item->valuedouble < (double)lo || item->valuedouble > (double)hi ||
        (double)(int)item->valuedouble != item->valuedouble) {
        snprintf(detail, sizeof(detail), "%s must be a whole number from %d to %d", name, lo, hi);
        return bad(err, err_len, "%s", detail);
    }
    *dst = (int)item->valuedouble;
    *found = true;
    return true;
}

/** Reads one optional finite number in lo..hi. */
static bool read_float(const cJSON *obj, const char *name, double lo, double hi, float *dst, char *err,
                       size_t err_len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, name); /* Member or NULL. */
    char detail[64];                                                /* Range text for the message. */

    if (item == NULL) {
        return true;
    }
    if (!is_number(item) || item->valuedouble < lo || item->valuedouble > hi) {
        snprintf(detail, sizeof(detail), "%s must be a number from %g to %g", name, lo, hi);
        return bad(err, err_len, "%s", detail);
    }
    *dst = (float)item->valuedouble;
    return true;
}

/** Reads one optional boolean. */
static bool read_bool(const cJSON *obj, const char *name, bool *dst, char *err, size_t err_len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, name); /* Member or NULL. */
    char detail[64];                                                /* Message text. */

    if (item == NULL) {
        return true;
    }
    if (!cJSON_IsBool(item)) {
        snprintf(detail, sizeof(detail), "%s must be true or false", name);
        return bad(err, err_len, "%s", detail);
    }
    *dst = cJSON_IsTrue(item);
    return true;
}

/** Returns the class index of name, or -1. */
static int class_index(const char *name)
{
    int i; /**< Class index. */

    for (i = 0; i < BREATH_MATERIAL_CLASS_COUNT; i++) {
        if (strcmp(name, breath_class_name((breath_material_class_t)i)) == 0) {
            return i;
        }
    }
    return -1;
}

/** Validates and applies one class policy object. */
static bool apply_class(breath_class_policy_t *policy, const cJSON *obj, const char *name, char *err,
                        size_t err_len)
{
    const cJSON *member = NULL; /* Iterated member. */
    int target = 0;             /* Parsed class target. */
    bool found = false;         /* target was present. */
    char pre[64];               /* Prefix with the class name. */

    if (!cJSON_IsObject(obj)) {
        snprintf(pre, sizeof(pre), "classes.%s must be an object", name);
        return bad(err, err_len, "%s", pre);
    }
    cJSON_ArrayForEach(member, obj) {
        if (member->string == NULL || !name_in(member->string, k_class_members, 2)) {
            snprintf(pre, sizeof(pre), "unknown member classes.%s.%s", name,
                     member->string != NULL ? member->string : "?");
            return bad(err, err_len, "%s", pre);
        }
    }
    if (!read_bool(obj, "heat", &policy->heat, err, err_len)) {
        return false;
    }
    if (!read_int(obj, "target_c", BREATH_CLASS_TARGET_MIN_C, BREATH_CLASS_TARGET_MAX_C, &target, &found, err,
                  err_len)) {
        return false;
    }
    if (found) {
        policy->target_c = (int8_t)target;
    }
    return true;
}

/** Validates and applies the "classes" object. */
static bool apply_classes(breath_class_policy_t *classes, const cJSON *obj, char *err, size_t err_len)
{
    const cJSON *cls = NULL; /* Iterated class. */

    if (!cJSON_IsObject(obj)) {
        return bad(err, err_len, "%s", "classes must be an object");
    }
    cJSON_ArrayForEach(cls, obj) {
        int index; /* Class index of the member name. */

        if (cls->string == NULL || (index = class_index(cls->string)) < 0) {
            return bad(err, err_len, "unknown material class \"%s\"", cls->string != NULL ? cls->string : "?");
        }
        if (!apply_class(&classes[index], cls, cls->string, err, err_len)) {
            return false;
        }
    }
    return true;
}

/** Validates and applies the "dry" object. */
static bool apply_dry(breath_dry_settings_t *dry, const cJSON *obj, char *err, size_t err_len)
{
    const cJSON *member = NULL; /* Iterated member. */
    const cJSON *preset;        /* Preset member. */
    int value = 0;              /* Parsed integer. */
    bool found = false;         /* Integer member was present. */
    size_t i;                   /* Preset index. */

    if (!cJSON_IsObject(obj)) {
        return bad(err, err_len, "%s", "dry must be an object");
    }
    cJSON_ArrayForEach(member, obj) {
        if (member->string == NULL || !name_in(member->string, k_dry_members, 3)) {
            return bad(err, err_len, "unknown member \"dry.%s\"", member->string != NULL ? member->string : "?");
        }
    }
    preset = cJSON_GetObjectItemCaseSensitive(obj, "preset");
    if (preset != NULL) {
        bool match = false; /* Name matched. */

        for (i = 0; i < sizeof(k_dry_names) / sizeof(k_dry_names[0]); i++) {
            if (cJSON_IsString(preset) && preset->valuestring != NULL &&
                strcmp(preset->valuestring, k_dry_names[i]) == 0) {
                dry->preset = (breath_dry_preset_t)i;
                match = true;
                break;
            }
        }
        if (!match) {
            return bad(err, err_len, "%s", "dry.preset must be one of: pla, petg, custom");
        }
    }
    if (!read_int(obj, "custom_c", BREATH_DRY_CUSTOM_MIN_C, BREATH_DRY_CUSTOM_MAX_C, &value, &found, err,
                  err_len)) {
        return false;
    }
    if (found) {
        dry->custom_c = (int8_t)value;
    }
    if (!read_int(obj, "custom_h", BREATH_DRY_CUSTOM_MIN_H, BREATH_DRY_CUSTOM_MAX_H, &value, &found, err,
                  err_len)) {
        return false;
    }
    if (found) {
        dry->custom_h = (uint8_t)value;
    }
    return true;
}

void breath_settings_defaults(breath_settings_t *settings)
{
    if (settings == NULL) {
        return;
    }
    memset(settings, 0, sizeof(*settings));
    settings->version = BREATH_SETTINGS_VERSION;
    settings->target_c = BREATH_TARGET_DEFAULT_C;
    settings->filter_trig_c = BREATH_FILTER_TRIGGER_C;
    settings->heat_trig_c = BREATH_HEATER_TRIGGER_C;
    settings->dry.preset = BREATH_DRY_PLA;
    settings->dry.custom_c = BREATH_DRY_PLA_C;
    settings->dry.custom_h = BREATH_DRY_PLA_H;
    memcpy(settings->classes, k_class_defaults, sizeof(settings->classes));
    settings->purge_s = BREATH_PURGE_DEFAULT_S;
    settings->filter_life_h = BREATH_FILTER_LIFE_DEFAULT_H;
    settings->off_chamber_c = 0.0f;
    settings->off_element_c = 0.0f;
}

bool breath_settings_migrate(breath_settings_t *settings)
{
    breath_settings_t before; /* Values before the clamp. */
    uint8_t i;                /* Class index. */

    if (settings == NULL) {
        return false;
    }
    before = *settings;
    if (settings->version != BREATH_SETTINGS_VERSION) {
        settings->version = BREATH_SETTINGS_VERSION;
    }
    if (settings->target_c < BREATH_TARGET_MIN_C || settings->target_c > BREATH_TARGET_MAX_C) {
        settings->target_c = BREATH_TARGET_DEFAULT_C;
    }
    if (settings->filter_trig_c < BREATH_TRIGGER_MIN_C || settings->filter_trig_c > BREATH_TRIGGER_MAX_C) {
        settings->filter_trig_c = BREATH_FILTER_TRIGGER_C;
    }
    if (settings->heat_trig_c < BREATH_TRIGGER_MIN_C || settings->heat_trig_c > BREATH_TRIGGER_MAX_C) {
        settings->heat_trig_c = BREATH_HEATER_TRIGGER_C;
    }
    if (settings->dry.preset > BREATH_DRY_CUSTOM) {
        settings->dry.preset = BREATH_DRY_PLA;
    }
    if (settings->dry.custom_c < BREATH_DRY_CUSTOM_MIN_C || settings->dry.custom_c > BREATH_DRY_CUSTOM_MAX_C) {
        settings->dry.custom_c = BREATH_DRY_PLA_C;
    }
    if (settings->dry.custom_h > BREATH_DRY_CUSTOM_MAX_H) {
        settings->dry.custom_h = BREATH_DRY_CUSTOM_MAX_H;
    }
    for (i = 0; i < BREATH_MATERIAL_CLASS_COUNT; i++) {
        if (settings->classes[i].target_c < BREATH_CLASS_TARGET_MIN_C ||
            settings->classes[i].target_c > BREATH_CLASS_TARGET_MAX_C) {
            settings->classes[i].target_c = k_class_defaults[i].target_c;
        }
    }
    if (settings->purge_s > BREATH_PURGE_MAX_S) {
        settings->purge_s = BREATH_PURGE_MAX_S;
    }
    if (settings->filter_life_h < BREATH_FILTER_LIFE_MIN_H || settings->filter_life_h > BREATH_FILTER_LIFE_MAX_H) {
        settings->filter_life_h = BREATH_FILTER_LIFE_DEFAULT_H;
    }
    if (!isfinite(settings->off_chamber_c) || settings->off_chamber_c < BREATH_SENSOR_OFFSET_MIN_C ||
        settings->off_chamber_c > BREATH_SENSOR_OFFSET_MAX_C) {
        settings->off_chamber_c = 0.0f;
    }
    if (!isfinite(settings->off_element_c) || settings->off_element_c < BREATH_SENSOR_OFFSET_MIN_C ||
        settings->off_element_c > BREATH_SENSOR_OFFSET_MAX_C) {
        settings->off_element_c = 0.0f;
    }
    return !settings_equal(&before, settings);
}

/** Applies one heater patch. With load set, a stored session_h member is skipped so an old record loads. */
static bool patch_impl(breath_settings_t *candidate, const cJSON *root, bool load, char *err, size_t err_len)
{
    breath_settings_t next;         /* Candidate under construction. */
    const cJSON *source = root;     /* Object that holds the heater members. */
    const cJSON *nested;            /* Nested "heater" object, when present. */
    const cJSON *member = NULL;     /* Iterated member. */
    const cJSON *section;           /* Nested section. */
    int value = 0;                  /* Parsed integer. */
    bool found = false;             /* Integer member was present. */
    char detail[80];                /* Message text for unknown members. */

    if (candidate == NULL || root == NULL) {
        return bad(err, err_len, "%s", "missing heater settings object");
    }
    nested = cJSON_GetObjectItemCaseSensitive(root, "heater");
    if (nested != NULL) {
        if (!cJSON_IsObject(nested)) {
            return bad(err, err_len, "%s", "heater must be an object");
        }
        source = nested;
    }
    if (!cJSON_IsObject(source)) {
        return bad(err, err_len, "%s", "heater settings must be an object");
    }
    next = *candidate;
    cJSON_ArrayForEach(member, source) {
        /* session_h was removed from the settings. A stored record that still holds it loads; a client patch is refused. */
        if (load && member->string != NULL && strcmp(member->string, "session_h") == 0) {
            continue;
        }
        if (member->string == NULL || !name_in(member->string, k_settings_members,
                                                sizeof(k_settings_members) / sizeof(k_settings_members[0]))) {
            if (member->string != NULL) {
                snprintf(detail, sizeof(detail), "unknown heater settings member \"%s\"", member->string);
                return bad(err, err_len, "%s", detail);
            }
            return bad(err, err_len, "%s", "unknown heater settings member");
        }
    }
    /* version is reported, never chosen by a client. A malformed value is still refused. */
    if (!read_int(source, "version", 0, 0xFFFF, &value, &found, err, err_len)) {
        return false;
    }
    if (!read_int(source, "target_c", BREATH_TARGET_MIN_C, BREATH_TARGET_MAX_C, &value, &found, err,
                  err_len)) {
        return false;
    }
    if (found) {
        next.target_c = (int8_t)value;
    }
    if (!read_int(source, "filter_trig_c", BREATH_TRIGGER_MIN_C, BREATH_TRIGGER_MAX_C, &value, &found, err,
                  err_len)) {
        return false;
    }
    if (found) {
        next.filter_trig_c = (int8_t)value;
    }
    if (!read_int(source, "heat_trig_c", BREATH_TRIGGER_MIN_C, BREATH_TRIGGER_MAX_C, &value, &found, err,
                  err_len)) {
        return false;
    }
    if (found) {
        next.heat_trig_c = (int8_t)value;
    }
    section = cJSON_GetObjectItemCaseSensitive(source, "dry");
    if (section != NULL && !apply_dry(&next.dry, section, err, err_len)) {
        return false;
    }
    section = cJSON_GetObjectItemCaseSensitive(source, "classes");
    if (section != NULL && !apply_classes(next.classes, section, err, err_len)) {
        return false;
    }
    if (!read_int(source, "purge_s", BREATH_PURGE_MIN_S, BREATH_PURGE_MAX_S, &value, &found, err, err_len)) {
        return false;
    }
    if (found) {
        next.purge_s = (uint16_t)value;
    }
    if (!read_int(source, "filter_life_h", BREATH_FILTER_LIFE_MIN_H, BREATH_FILTER_LIFE_MAX_H, &value, &found,
                  err, err_len)) {
        return false;
    }
    if (found) {
        next.filter_life_h = (uint16_t)value;
    }
    if (!read_float(source, "off_chamber_c", BREATH_SENSOR_OFFSET_MIN_C, BREATH_SENSOR_OFFSET_MAX_C,
                    &next.off_chamber_c, err, err_len)) {
        return false;
    }
    if (!read_float(source, "off_element_c", BREATH_SENSOR_OFFSET_MIN_C, BREATH_SENSOR_OFFSET_MAX_C,
                    &next.off_element_c, err, err_len)) {
        return false;
    }
    *candidate = next;
    return true;
}

bool breath_settings_patch(breath_settings_t *candidate, const cJSON *root, char *err, size_t err_len)
{
    return patch_impl(candidate, root, false, err, err_len);
}

bool breath_settings_patch_load(breath_settings_t *candidate, const cJSON *root, char *err, size_t err_len)
{
    return patch_impl(candidate, root, true, err, err_len);
}

bool breath_settings_json(cJSON *root, const breath_settings_t *settings)
{
    cJSON *heater;  /* "heater" object under construction. */
    cJSON *dry;     /* "dry" object under construction. */
    cJSON *classes; /* "classes" object under construction. */
    cJSON *cls;     /* One class policy object. */
    int i;          /* Class index. */

    if (root == NULL || settings == NULL) {
        return false;
    }
    heater = cJSON_AddObjectToObject(root, "heater");
    if (heater == NULL || cJSON_AddNumberToObject(heater, "version", settings->version) == NULL ||
        cJSON_AddNumberToObject(heater, "target_c", settings->target_c) == NULL ||
        cJSON_AddNumberToObject(heater, "filter_trig_c", settings->filter_trig_c) == NULL ||
        cJSON_AddNumberToObject(heater, "heat_trig_c", settings->heat_trig_c) == NULL) {
        return false;
    }
    dry = cJSON_AddObjectToObject(heater, "dry");
    if (dry == NULL || cJSON_AddStringToObject(dry, "preset", breath_dry_preset_name(settings->dry.preset)) == NULL ||
        cJSON_AddNumberToObject(dry, "custom_c", settings->dry.custom_c) == NULL ||
        cJSON_AddNumberToObject(dry, "custom_h", settings->dry.custom_h) == NULL) {
        return false;
    }
    classes = cJSON_AddObjectToObject(heater, "classes");
    if (classes == NULL) {
        return false;
    }
    for (i = 0; i < BREATH_MATERIAL_CLASS_COUNT; i++) {
        cls = cJSON_AddObjectToObject(classes, breath_class_name((breath_material_class_t)i));
        if (cls == NULL || cJSON_AddBoolToObject(cls, "heat", settings->classes[i].heat) == NULL ||
            cJSON_AddNumberToObject(cls, "target_c", settings->classes[i].target_c) == NULL) {
            return false;
        }
    }
    return cJSON_AddNumberToObject(heater, "purge_s", settings->purge_s) != NULL &&
           cJSON_AddNumberToObject(heater, "filter_life_h", settings->filter_life_h) != NULL &&
           cJSON_AddNumberToObject(heater, "off_chamber_c", settings->off_chamber_c) != NULL &&
           cJSON_AddNumberToObject(heater, "off_element_c", settings->off_element_c) != NULL;
}

uint32_t breath_settings_diff(const breath_settings_t *a, const breath_settings_t *b)
{
    if (a == NULL || b == NULL) {
        return BREATH_CHG_HEATER;
    }
    return settings_equal(a, b) ? 0u : BREATH_CHG_HEATER;
}
