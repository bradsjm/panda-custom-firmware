/**
 * Heater settings codec of the Breath extension. Slice A freezes the defaults, migration, and member names. A patch
 * is refused until Slice E implements the validation, so no settings value can enable heat early.
 * Owner: Breath product, Slice E. Contract: system contract 7.1.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "breath_settings.h"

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
    settings->session_h = BREATH_SESSION_DEFAULT_H;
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
    if (settings->session_h < BREATH_SESSION_MIN_H || settings->session_h > BREATH_SESSION_MAX_H) {
        settings->session_h = BREATH_SESSION_DEFAULT_H;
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
    return memcmp(&before, settings, sizeof(*settings)) != 0;
}

bool breath_settings_patch(breath_settings_t *candidate, const cJSON *root, char *err, size_t err_len)
{
    (void)candidate;
    (void)root;
    if (err != NULL && err_len > 0) {
        snprintf(err, err_len, "heater settings are not writable yet");
    }
    return false;
}

bool breath_settings_json(cJSON *root, const breath_settings_t *settings)
{
    if (root == NULL || settings == NULL) {
        return false;
    }
    return cJSON_AddNumberToObject(root, "version", settings->version) != NULL;
}

uint32_t breath_settings_diff(const breath_settings_t *a, const breath_settings_t *b)
{
    (void)a;
    (void)b;
    return 0u;
}
