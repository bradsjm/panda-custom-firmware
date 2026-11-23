/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath extension hooks: startup stages, the shared printer settings with the heater settings member, the
 * native state additions, the Home Assistant additions, and the OTA handshake. The heater family accepts the Bambu
 * or none source and no light, power, or Touch root member.
 * Owner: Breath product. Contract: system contract 6.6, 7.1, and 10.3, amendments A5 and A7.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_err.h"
#include "esp_log.h"

#include "cJSON.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_printer_settings.h"

#include "breath_native_json.h"

#include "breath_control.h"
#include "breath_settings.h"

/** Log tag of the extension hooks. */
static const char *TAG = "breath_ext";

/** Root settings members that belong to another product family and are never valid here. */
static const char *const k_foreign_members[] = {
    "light", "pwr", "power", "touch",
};

void pd_ext_start(pd_ext_start_stage_t stage)
{
    esp_err_t err; /* Result of the owner start. */

    switch (stage) {
    case PD_EXT_START_EARLY:
        /* The owner starts the inputs and samples before it acknowledges. A failed start leaves every output off
         * and every output command gets 503. */
        err = breath_control_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "output owner failed to start: %s", esp_err_to_name(err));
        }
        break;
    case PD_EXT_START_NETWORK_READY:
        /* The shared printer modules own the transport; the relay path is the normal case (amendment R2). */
        err = pd_printer_start();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "printer start failed: %s", esp_err_to_name(err));
        }
        break;
    case PD_EXT_START_LATE:
    case PD_EXT_START_SAFE:
    default:
        /* Safe mode starts no output-test owner; app_main already left the outputs off. */
        break;
    }
}

void pd_ext_apply_printer(uint32_t mask)
{
    if ((mask & (PD_CHG_SOURCE | PD_CHG_PRINTER)) != 0u) {
        pd_printer_apply(mask);
    }
}

void pd_ext_apply(uint32_t mask)
{
    (void)mask; /* The owner copies settings every pass; no module holds a settings copy. */
}

void pd_ext_settings_defaults(pd_settings_t *settings)
{
    if (settings != NULL) {
        /* The printer link is the source of the filament data, so a new record selects Bambu with SSDP following. */
        settings->printer.source = PD_SRC_BAMBU;
        settings->printer.auto_address = true;
        breath_settings_defaults(&settings->heater);
    }
}

bool pd_ext_settings_patch(pd_ext_settings_stage_t stage, pd_settings_t *settings, const pd_settings_t *before,
                           const cJSON *root, bool load, char *error, size_t error_len)
{
    size_t i; /* Forbidden-member index. */

    (void)before;
    if (settings == NULL) {
        return false;
    }
    if (root == NULL) {
        return true;
    }
    for (i = 0; i < sizeof(k_foreign_members) / sizeof(k_foreign_members[0]); i++) {
        if (cJSON_GetObjectItemCaseSensitive(root, k_foreign_members[i]) != NULL) {
            snprintf(error, error_len, "the heater product has no %s settings", k_foreign_members[i]);
            return false;
        }
    }
    if (stage == PD_EXT_SETTINGS_BEFORE_HA) {
        /* Bambu or none only: Home Assistant snapshots and DDP are light sources (system contract 7.1). */
        return pd_printer_settings_patch_nested(settings, root, PD_PRINTER_SRC_HEATER, error, error_len);
    }
    /* Only a "heater" member enters the heater codec; every other core member belongs to another hook stage. */
    if (cJSON_GetObjectItemCaseSensitive(root, "heater") == NULL) {
        return true;
    }
    return load ? breath_settings_patch_load(&settings->heater, root, error, error_len)
                : breath_settings_patch(&settings->heater, root, error, error_len);
}

bool pd_ext_settings_json(pd_ext_settings_stage_t stage, cJSON *root, const pd_settings_t *settings,
                          bool credentials)
{
    if (root == NULL || settings == NULL) {
        return false;
    }
    if (stage == PD_EXT_SETTINGS_BEFORE_HA) {
        return pd_printer_settings_json(root, settings, credentials);
    }
    return breath_settings_json(root, &settings->heater);
}

/** The change-group table of the heater family, in the documented order. */
static const pd_ext_change_group_t k_change_groups[] = {
    {PD_CHG_DEVICE, "device"}, {PD_CHG_WIFI, "wifi"},      {PD_CHG_SOURCE, "source"},
    {PD_CHG_PRINTER, "printer"}, {PD_CHG_HA, "ha"},         {PD_CHG_HEATER, "heater"},
};

const pd_ext_change_group_t *pd_ext_change_groups(size_t *count)
{
    if (count != NULL) {
        *count = sizeof(k_change_groups) / sizeof(k_change_groups[0]);
    }
    return k_change_groups;
}

uint32_t pd_ext_settings_diff(const pd_settings_t *a, const pd_settings_t *b)
{
    if (a == NULL || b == NULL) {
        return PD_CHG_SOURCE | PD_CHG_PRINTER | PD_CHG_HEATER;
    }
    return pd_printer_settings_diff(a, b) |
           (breath_settings_diff(&a->heater, &b->heater) != 0u ? PD_CHG_HEATER : 0u);
}

bool pd_ext_settings_migrate(pd_settings_t *settings)
{
    return settings != NULL && breath_settings_migrate(&settings->heater);
}

void pd_ext_settings_reset(pd_settings_t *settings)
{
    if (settings != NULL) {
        breath_settings_defaults(&settings->heater);
    }
}

uint32_t pd_ext_settings_intent(const cJSON *root)
{
    (void)root;
    return 0; /* The heater family has no deferred settings intent. */
}

void pd_ext_settings_applied(uint32_t intent, const pd_settings_t *after)
{
    (void)intent;
    (void)after;
}

esp_err_t pd_ext_settings_printer_ip(pd_settings_t *candidate, const char *serial, const char *ip, bool *changed)
{
    return pd_printer_settings_printer_ip(candidate, serial, ip, changed);
}

/** Captures nothing: the state document is captured once by pd_ext_state_printer_capture(). */
void pd_ext_state_status_capture(pd_ext_state_capture_t *out)
{
    (void)out;
}

/** Captures nothing: the state document is captured once by pd_ext_state_printer_capture(). */
void pd_ext_state_frame_capture(pd_ext_state_capture_t *out)
{
    (void)out;
}

/** Captures the snapshot, the printer snapshot, and the relay status in one lock hold for the state document. */
void pd_ext_state_printer_capture(pd_ext_state_capture_t *out)
{
    if (out != NULL) {
        out->reserved = 0u;
        breath_control_capture(&out->snapshot, &out->printer, &out->relay);
    }
}

/** Captures nothing: the state document is captured once by pd_ext_state_printer_capture(). */
void pd_ext_state_relay_capture(pd_ext_state_capture_t *out)
{
    (void)out;
}

bool pd_ext_state_printer_json(cJSON *root, const pd_settings_t *settings, pd_ext_state_capture_t *capture,
                               int64_t now_us)
{
    if (root == NULL || settings == NULL || capture == NULL) {
        return false;
    }
    /* The printer and relay values come from the same owner pass as the snapshot. */
    return breath_native_printer_json(root, settings, &capture->snapshot, &capture->printer, &capture->relay,
                                      now_us);
}

bool pd_ext_state_json(cJSON *root, const pd_settings_t *settings, pd_ext_state_capture_t *capture)
{
    if (root == NULL || capture == NULL) {
        return false;
    }
    return breath_native_heater_json(root, &settings->heater, &capture->snapshot);
}

/** Captures the snapshot, the printer snapshot, and the relay status in one lock hold for the HA document. */
void pd_ext_ha_printer_capture(pd_ext_ha_capture_t *out)
{
    if (out != NULL) {
        out->reserved = 0u;
        breath_control_capture(&out->snapshot, &out->printer, &out->relay);
    }
}

/** Captures nothing: the HA document is captured once by pd_ext_ha_printer_capture(). */
void pd_ext_ha_capture(pd_ext_ha_capture_t *out, const pd_settings_t *settings)
{
    (void)out;
    (void)settings;
}

char *pd_ext_ha_logo_state(void)
{
    return NULL; /* No logo string. */
}

void pd_ext_ota(bool active)
{
    breath_control_ota(active);
}

void pd_ext_button_short(void)
{
    /* No shared button task: descriptor button_gpio is -1 and the panel task reads the four buttons itself. */
}
