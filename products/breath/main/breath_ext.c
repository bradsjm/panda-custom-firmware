/**
 * Panda Breath extension hooks other than the probe route and the commands: startup stages, settings rejection,
 * empty state and Home Assistant additions, and the OTA handshake. The heater product has no product settings and
 * no Home Assistant entities.
 * Owner: Breath product. Contract: contract.md sections 6.6, 7.3, and 10 slice 3, amendments A5 and A7.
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

#include "breath_control.h"

/** Log tag of the extension hooks. */
static const char *TAG = "breath_ext";

/** Root settings members that belong to another product family and are never valid here. */
static const char *const k_foreign_members[] = {
    "light", "source", "printer", "pwr", "power", "touch", "heater", "probe",
};

void pd_ext_start(pd_ext_start_stage_t stage)
{
    esp_err_t err; /* Result of the owner start. */

    switch (stage) {
    case PD_EXT_START_EARLY:
        /* The owner reads the inventory, starts the inputs, and samples before it acknowledges. A failed start
         * leaves every output off and every output command gets 503. */
        err = breath_control_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "output owner failed to start: %s", esp_err_to_name(err));
        }
        break;
    case PD_EXT_START_NETWORK_READY:
    case PD_EXT_START_LATE:
    case PD_EXT_START_SAFE:
    default:
        /* Safe mode starts no output-test owner; app_main already left the outputs off. */
        break;
    }
}

void pd_ext_apply_printer(uint32_t mask)
{
    (void)mask; /* The heater family has no printer. */
}

void pd_ext_apply(uint32_t mask)
{
    (void)mask; /* No product setting changes at runtime. */
}

void pd_ext_settings_defaults(pd_settings_t *settings)
{
    (void)settings; /* No product settings. */
}

bool pd_ext_settings_patch(pd_ext_settings_stage_t stage, pd_settings_t *settings, const pd_settings_t *before,
                           const cJSON *root, bool load, char *error, size_t error_len)
{
    size_t i; /* Forbidden-member index. */

    (void)stage;
    (void)settings;
    (void)before;
    (void)load;
    if (root == NULL) {
        return true;
    }
    for (i = 0; i < sizeof(k_foreign_members) / sizeof(k_foreign_members[0]); i++) {
        if (cJSON_GetObjectItemCaseSensitive(root, k_foreign_members[i]) != NULL) {
            snprintf(error, error_len, "the heater product has no %s settings", k_foreign_members[i]);
            return false;
        }
    }
    return true;
}

bool pd_ext_settings_json(pd_ext_settings_stage_t stage, cJSON *root, const pd_settings_t *settings,
                          bool credentials)
{
    (void)stage;
    (void)root;
    (void)settings;
    (void)credentials;
    return true; /* No product settings. */
}

uint32_t pd_ext_settings_diff(const pd_settings_t *a, const pd_settings_t *b)
{
    (void)a;
    (void)b;
    return 0u;
}

bool pd_ext_settings_migrate(pd_settings_t *settings)
{
    (void)settings;
    return false; /* No product settings to fix. */
}

void pd_ext_settings_reset(pd_settings_t *settings)
{
    (void)settings; /* No product settings. */
}

esp_err_t pd_ext_settings_printer_ip(pd_settings_t *candidate, const char *serial, const char *ip, bool *changed)
{
    (void)candidate;
    (void)serial;
    (void)ip;
    if (changed != NULL) {
        *changed = false;
    }
    return ESP_ERR_INVALID_STATE; /* The heater family has no printer binding. */
}

void pd_ext_state_status_capture(pd_ext_state_capture_t *out)
{
    if (out != NULL) {
        out->reserved = 0u;
    }
}

void pd_ext_state_frame_capture(pd_ext_state_capture_t *out)
{
    if (out != NULL) {
        out->reserved = 0u;
    }
}

void pd_ext_state_printer_capture(pd_ext_state_capture_t *out)
{
    if (out != NULL) {
        out->reserved = 0u;
    }
}

void pd_ext_state_relay_capture(pd_ext_state_capture_t *out)
{
    if (out != NULL) {
        out->reserved = 0u;
    }
}

bool pd_ext_state_printer_json(cJSON *root, const pd_settings_t *settings, pd_ext_state_capture_t *capture,
                               int64_t now_us)
{
    (void)root;
    (void)settings;
    (void)capture;
    (void)now_us;
    return true;
}

bool pd_ext_state_json(cJSON *root, pd_ext_state_capture_t *capture)
{
    (void)root;
    (void)capture;
    return true;
}

void pd_ext_ha_printer_capture(pd_ext_ha_capture_t *out)
{
    if (out != NULL) {
        out->reserved = 0u;
    }
}

void pd_ext_ha_capture(pd_ext_ha_capture_t *out, const pd_settings_t *settings)
{
    (void)settings;
    if (out != NULL) {
        out->reserved = 0u;
    }
}

bool pd_ext_ha_state_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture)
{
    (void)root;
    (void)settings;
    (void)capture;
    return true; /* No Home Assistant heater entities. */
}

bool pd_ext_ha_printer_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture,
                            const char *last_event)
{
    (void)root;
    (void)settings;
    (void)capture;
    (void)last_event;
    return true;
}

char *pd_ext_ha_logo_state(void)
{
    return NULL; /* No logo string. */
}

bool pd_ext_ha_components(pd_ext_ha_components_stage_t stage, cJSON *components, const pd_settings_t *settings,
                          bool removal_stubs)
{
    (void)stage;
    (void)components;
    (void)settings;
    (void)removal_stubs;
    return true;
}

bool pd_ext_ha_command(const char *suffix, const char *payload, size_t len)
{
    (void)suffix;
    (void)payload;
    (void)len;
    return false;
}

bool pd_ext_ha_input(const char *suffix, const char *payload, size_t len, bool retained)
{
    (void)suffix;
    (void)payload;
    (void)len;
    (void)retained;
    return false;
}

void pd_ext_ha_up(bool up)
{
    (void)up;
}

void pd_ext_ha_availability(bool force)
{
    (void)force;
}

void pd_ext_ha_reset(void)
{
}

const char *pd_ext_ha_topic(pd_ext_ha_topics_stage_t stage, size_t index)
{
    (void)stage;
    (void)index;
    return NULL;
}

void pd_ext_ota(bool active)
{
    breath_control_ota(active);
}

void pd_ext_button_short(void)
{
    /* No shared button task: descriptor button_gpio is -1 and the physical buttons are probe inputs only. */
}
