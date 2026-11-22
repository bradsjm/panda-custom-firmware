/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Home Assistant state, commands, and discovery of the Breath heater. The shared core transport stays the only MQTT
 * client. Stock state keys stay flat; new values live in the nested "heater" object (system contract 6.4 and 9).
 * Owner: Breath product, Slice G. Contract: system contract 6.4 and 9.
 */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "esp_log.h"

#include "cJSON.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_ha_internal.h"

#include "breath_change.h"
#include "breath_control.h"
#include "breath_legacy.h"
#include "breath_native_json.h"
#include "breath_printer.h"
#include "breath_settings.h"
#include "breath_types.h"


/** Log tag of the Home Assistant extension. */
static const char *TAG = "breath_ha";

/** Copies the uppercase station MAC. */
static void mac12(char *out, size_t len)
{
    const char *mac = pd_net_mac_id(); /* Lowercase MAC. */
    size_t i;                          /* Character index. */

    snprintf(out, len, "%s", mac != NULL ? mac : "");
    for (i = 0; out[i] != '\0'; i++) {
        out[i] = (char)toupper((unsigned char)out[i]);
    }
}

bool pd_ext_ha_state_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture)
{
    if (root == NULL || settings == NULL || capture == NULL) {
        return false;
    }
    return breath_legacy_ha_state_json(root, settings, &capture->snapshot) &&
           breath_native_heater_json(root, &settings->heater, &capture->snapshot);
}

bool pd_ext_ha_printer_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture,
                            const char *last_event)
{
    pd_printer_snapshot_t printer; /* Shared printer snapshot. */
    pd_relay_status_t relay;       /* Sharing status of this device. */

    (void)last_event;
    if (root == NULL || settings == NULL || capture == NULL) {
        return false;
    }
    pd_printer_get(&printer);
    pd_relay_status(&relay);
    return breath_native_printer_json(root, settings, &capture->snapshot, &printer, &relay, esp_timer_get_time());
}

/** One discovery entity. The table is the only list of the entities that this firmware publishes. */
typedef struct {
    const char *key;             /**< State key and discovery sub-path. */
    const char *component;       /**< HA component. */
    const char *name;            /**< Entity name. */
    const char *value;           /**< Value template, NULL when the entity has no state. */
    const char *command;         /**< Command template or button payload, NULL when the entity has no command. */
    const char *const *options;  /**< Select options, NULL when the entity is not a select. */
    size_t option_count;         /**< Number of entries in options. */
    const char *unit;            /**< Unit of measurement, NULL when none. */
    const char *device_class;    /**< Device class, NULL when none. */
    const char *state_class;     /**< State class, NULL when none. */
    const char *entity_category; /**< Entity category, NULL when none. */
    const char *icon;            /**< Icon, NULL when none. */
    int min;                     /**< Number minimum when have_range is set. */
    int max;                     /**< Number maximum when have_range is set. */
    bool have_range;             /**< True for a number entity. */
    bool has_state;              /**< True when the entity reads the state topic. */
    bool restart;                /**< True when the command topic is /restart. */
    bool payload_press;          /**< True when command holds a button payload instead of a template. */
} ha_entity_t;

/** Options of the Working Mode select. */
static const char *const s_mode_options[] = {"auto mode", "power on", "filament drying"};
/** Options of the Filament Drying Mode select. */
static const char *const s_preset_options[] = {"pla", "petg", "custom"};

/** Discovery entities: the stock set and the added heater entities of contract 9, in discovery order. */
static const ha_entity_t k_entities[] = {
    {"chamber_temp", "sensor", "Chamber Temperature", "{{ value_json.chamber_temp }}", NULL, NULL, 0, "°C",
     "temperature", "measurement", NULL, NULL, 0, 0, false, true, false, false},
    {"work_on", "switch", "Work On", "{{ 'ON' if value_json.work_on else 'OFF' }}",
     "{\"work_on\":\"{{ value }}\"}", NULL, 0, NULL, NULL, NULL, NULL, NULL, 0, 0, false, true, false, false},
    {"mode", "select", "Working Mode", "{{ value_json.mode }}", "{\"mode\":\"{{ value }}\"}", s_mode_options, 3,
     NULL, NULL, NULL, NULL, NULL, 0, 0, false, true, false, false},
    {"filament_drying_mode", "select", "Filament Drying Mode", "{{ value_json.filament_drying_mode }}",
     "{\"filament_drying_mode\":\"{{ value }}\"}", s_preset_options, 3, NULL, NULL, NULL, NULL, NULL, 0, 0, false,
     true, false, false},
    {"target_temp", "number", "Target Temperature", "{{ value_json.target_temp }}",
     "{\"target_temp\":{{ value |int }}}", NULL, 0, "°C", "temperature", NULL, NULL, NULL, BREATH_TARGET_MIN_C,
     BREATH_TARGET_MAX_C, true, true, false, false},
    {"filter_temp", "number", "Filter Trigger Temperature", "{{ value_json.filter_temp }}",
     "{\"filter_temp\":{{ value |int }}}", NULL, 0, "°C", "temperature", NULL, NULL, NULL, BREATH_TRIGGER_MIN_C,
     BREATH_TRIGGER_MAX_C, true, true, false, false},
    {"heater_temp", "number", "Heater Trigger Temperature", "{{ value_json.heater_temp }}",
     "{\"heater_temp\":{{ value |int }}}", NULL, 0, "°C", "temperature", NULL, NULL, NULL, BREATH_TRIGGER_MIN_C,
     BREATH_TRIGGER_MAX_C, true, true, false, false},
    {"custom_temp", "number", "Custom Temperature", "{{ value_json.custom_temp }}",
     "{\"custom_temp\":{{ value |int }}}", NULL, 0, "°C", "temperature", NULL, NULL, NULL, BREATH_DRY_CUSTOM_MIN_C,
     BREATH_DRY_CUSTOM_MAX_C, true, true, false, false},
    {"custom_timer", "number", "Custom Timer", "{{ value_json.custom_timer }}",
     "{\"custom_timer\":{{ value |int }}}", NULL, 0, "h", NULL, NULL, NULL, NULL, BREATH_DRY_CUSTOM_MIN_H,
     BREATH_DRY_CUSTOM_MAX_H, true, true, false, false},
    {"drying_remaining_min", "sensor", "Drying Remaining Time", "{{ value_json.drying_remaining_min }}", NULL, NULL, 0,
     "min", NULL, NULL, NULL, "mdi:timer-outline", 0, 0, false, true, false, false},
    {"drying_running", "switch", "Drying Timer Running", "{{ 'ON' if value_json.drying_running else 'OFF' }}",
     "{\"drying_running\":\"{{ value }}\"}", NULL, 0, NULL, NULL, NULL, NULL, NULL, 0, 0, false, true, false, false},
    {"printer_sn", "sensor", "Printer SN", "{{ value_json.printer_sn }}", NULL, NULL, 0, NULL, NULL, NULL,
     "diagnostic", NULL, 0, 0, false, true, false, false},
    {"printer_bind", "sensor", "Printer Bind Status", "{{ value_json.printer_bind }}", NULL, NULL, 0, NULL, NULL,
     NULL, "diagnostic", NULL, 0, 0, false, true, false, false},
    {"printer_ip", "sensor", "Printer IP", "{{ value_json.printer_ip }}", NULL, NULL, 0, NULL, NULL, NULL,
     "diagnostic", NULL, 0, 0, false, true, false, false},
    {"printer_name", "sensor", "Printer Name", "{{ value_json.printer_name }}", NULL, NULL, 0, NULL, NULL, NULL,
     "diagnostic", NULL, 0, 0, false, true, false, false},
    {"element_temp", "sensor", "Element temperature", "{{ value_json.heater.element.c }}", NULL, NULL, 0, "°C",
     "temperature", "measurement", NULL, NULL, 0, 0, false, true, false, false},
    {"effective_target", "sensor", "Effective chamber target", "{{ value_json.heater.target.eff_c }}", NULL, NULL, 0,
     "°C", "temperature", NULL, NULL, NULL, 0, 0, false, true, false, false},
    {"operating_state", "sensor", "Operating state", "{{ value_json.heater.op }}", NULL, NULL, 0, NULL, NULL, NULL,
     NULL, "mdi:state-machine", 0, 0, false, true, false, false},
    {"inhibit_reason", "sensor", "Inhibit reason", "{{ value_json.heater.inhibit or 'none' }}", NULL, NULL, 0, NULL,
     NULL, NULL, NULL, "mdi:alert-circle-outline", 0, 0, false, true, false, false},
    {"active_material", "sensor", "Active material", "{{ value_json.heater.material.name }}", NULL, NULL, 0, NULL,
     NULL, NULL, NULL, "mdi:filament", 0, 0, false, true, false, false},
    {"material_class", "sensor", "Material class", "{{ value_json.heater.material.cls }}", NULL, NULL, 0, NULL, NULL,
     NULL, NULL, NULL, 0, 0, false, true, false, false},
    {"filter_used", "sensor", "Filter used hours", "{{ value_json.heater.filter.used_h }}", NULL, NULL, 0, "h", NULL,
     "measurement", NULL, NULL, 0, 0, false, true, false, false},
    {"filter_left", "sensor", "Filter remaining hours", "{{ value_json.heater.filter.left_h }}", NULL, NULL, 0, "h",
     NULL, "measurement", NULL, NULL, 0, 0, false, true, false, false},
    {"purge_left", "sensor", "Purge time remaining", "{{ value_json.heater.purge_left_s }}", NULL, NULL, 0, "s", NULL,
     NULL, NULL, NULL, 0, 0, false, true, false, false},
    {"latest_fault", "sensor", "Latest fault", "{{ value_json.heater.fault.code or 'none' }}", NULL, NULL, 0, NULL,
     NULL, NULL, NULL, "mdi:alert", 0, 0, false, true, false, false},
    {"heater_active", "binary_sensor", "Heater active", "{{ 'ON' if value_json.heater.heater_on else 'OFF' }}", NULL,
     NULL, 0, NULL, NULL, NULL, NULL, "mdi:radiator", 0, 0, false, true, false, false},
    {"blower_active", "binary_sensor", "Blower active", "{{ 'ON' if value_json.heater.blower_on else 'OFF' }}", NULL,
     NULL, 0, NULL, NULL, NULL, NULL, "mdi:fan", 0, 0, false, true, false, false},
    {"filter_due", "binary_sensor", "Filter replacement due",
     "{{ 'ON' if value_json.heater.filter.due else 'OFF' }}", NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, 0, 0, false,
     true, false, false},
    {"heater_fault", "binary_sensor", "Heater fault",
     "{{ 'ON' if value_json.heater.fault.code is not none else 'OFF' }}", NULL, NULL, 0, NULL, "problem", NULL, NULL,
     NULL, 0, 0, false, true, false, false},
    {"printer_link_problem", "binary_sensor", "Printer link problem",
     "{{ 'ON' if value_json.printer.link != 'live' else 'OFF' }}", NULL, NULL, 0, NULL, "problem", NULL, NULL, NULL, 0,
     0, false, true, false, false},
    {"sensor_problem", "binary_sensor", "Sensor problem",
     "{{ 'ON' if not (value_json.heater.chamber.valid and value_json.heater.element.valid) else 'OFF' }}", NULL, NULL,
     0, NULL, "problem", NULL, NULL, NULL, 0, 0, false, true, false, false},
    {"persist_problem", "binary_sensor", "Persistence problem",
     "{{ 'ON' if not value_json.heater.filter.persist_ok else 'OFF' }}", NULL, NULL, 0, NULL, "problem", NULL, NULL,
     NULL, 0, 0, false, true, false, false},
    {"filter_life", "number", "Filter life", "{{ value_json.filter_life_h }}",
     "{\"filter_life_h\":{{ value |int }}}", NULL, 0, "h", NULL, NULL, NULL, NULL, BREATH_FILTER_LIFE_MIN_H,
     BREATH_FILTER_LIFE_MAX_H, true, true, false, false},
    {"purge_duration", "number", "Purge duration", "{{ value_json.purge_s }}", "{\"purge_s\":{{ value |int }}}", NULL,
     0, "s", NULL, NULL, NULL, NULL, BREATH_PURGE_MIN_S, BREATH_PURGE_MAX_S, true, true, false, false},
    {"filter_reset", "button", "Reset filter", NULL, "{\"filter_reset\":true}", NULL, 0, NULL, NULL, NULL, "config",
     NULL, 0, 0, false, false, false, true},
    {"restart", "button", "Restart", NULL, "PRESS", NULL, 0, NULL, "restart", NULL, "config", NULL, 0, 0, false,
     false, true, true},
};

/** Adds one select option list and reports success. */
static bool add_options(cJSON *root, const ha_entity_t *entity)
{
    cJSON *array; /* Options array. */

    if (entity->options == NULL || entity->option_count == 0) {
        return true;
    }
    array = cJSON_AddArrayToObject(root, "options");
    if (array == NULL) {
        return false;
    }
    for (size_t i = 0; i < entity->option_count; i++) {
        cJSON *item = cJSON_CreateString(entity->options[i]); /* One option. */
        if (item == NULL || !cJSON_AddItemToArray(array, item)) {
            cJSON_Delete(item);
            return false;
        }
    }
    return true;
}

/** Builds one discovery config document. */
static bool build_entity_json(cJSON *root, const ha_entity_t *entity, const char *state, const char *avail,
                              const char *base, const char *device_id, const char *uid)
{
    cJSON *device; /* Device block. */

    if (!pd_ha_add_str(root, "name", entity->name) || !pd_ha_add_str(root, "unique_id", uid) ||
        !pd_ha_add_str(root, "availability_topic", avail)) {
        return false;
    }
    if (entity->has_state && !pd_ha_add_str(root, "state_topic", state)) {
        return false;
    }
    if (entity->value != NULL && !pd_ha_add_str(root, "value_template", entity->value)) {
        return false;
    }
    if (entity->command != NULL) {
        char topic[96]; /* Command topic. */
        snprintf(topic, sizeof(topic), "%s/%s", base, entity->restart ? "restart" : "command");
        if (!pd_ha_add_str(root, "command_topic", topic)) {
            return false;
        }
        if (entity->payload_press) {
            if (!pd_ha_add_str(root, "payload_press", entity->command)) {
                return false;
            }
        } else if (!pd_ha_add_str(root, "command_template", entity->command)) {
            return false;
        }
    }
    if (!add_options(root, entity)) {
        return false;
    }
    if (strcmp(entity->component, "switch") == 0 || strcmp(entity->component, "binary_sensor") == 0) {
        if (!pd_ha_add_str(root, "payload_on", "ON") || !pd_ha_add_str(root, "payload_off", "OFF")) {
            return false;
        }
    }
    if (entity->unit != NULL && !pd_ha_add_str(root, "unit_of_measurement", entity->unit)) {
        return false;
    }
    if (entity->device_class != NULL && !pd_ha_add_str(root, "device_class", entity->device_class)) {
        return false;
    }
    if (entity->state_class != NULL && !pd_ha_add_str(root, "state_class", entity->state_class)) {
        return false;
    }
    if (entity->entity_category != NULL && !pd_ha_add_str(root, "entity_category", entity->entity_category)) {
        return false;
    }
    if (entity->icon != NULL && !pd_ha_add_str(root, "icon", entity->icon)) {
        return false;
    }
    if (entity->have_range &&
        (!pd_ha_add_num(root, "min", entity->min) || !pd_ha_add_num(root, "max", entity->max) ||
         !pd_ha_add_num(root, "step", 1) || !pd_ha_add_str(root, "mode", "box"))) {
        return false;
    }
    device = cJSON_AddObjectToObject(root, "device");
    if (device == NULL) {
        return false;
    }
    return pd_ha_add_str(device, "identifiers", device_id) && pd_ha_add_str(device, "name", pd_product()->name) &&
           pd_ha_add_str(device, "manufacturer", "BTT") && pd_ha_add_str(device, "model", "Panda Breath") &&
           pd_ha_add_str(device, "sw_version", esp_app_get_description()->version);
}

bool pd_ext_ha_discovery_publish(bool removal)
{
    char state[64];  /* State topic. */
    char avail[64];  /* Availability topic. */
    char base[64];   /* Command base topic. */
    char mac[16];    /* Uppercase MAC. */
    char prefix[40]; /* Unique-id prefix. */
    char topic[128]; /* Discovery topic. */
    char uid[64];    /* Entity unique id. */
    bool ok = true;  /* Result. */

    pd_ha_topic(state, sizeof(state), "/state");
    pd_ha_topic(avail, sizeof(avail), "/availability");
    pd_ha_topic(base, sizeof(base), "");
    mac12(mac, sizeof(mac));
    snprintf(prefix, sizeof(prefix), "%s_%s", pd_product()->ha_id, mac);
    for (size_t i = 0; i < sizeof(k_entities) / sizeof(k_entities[0]) && ok; i++) {
        const ha_entity_t *entity = &k_entities[i]; /* Entity. */
        cJSON *root;                                /* Config document. */
        char *json;                                 /* Serialized config. */

        snprintf(uid, sizeof(uid), "%s_%s", prefix, entity->key);
        snprintf(topic, sizeof(topic), "homeassistant/%s/%s/%s/config", entity->component, prefix, entity->key);
        if (removal) {
            ok = pd_ha_publish(topic, "", 1, 1);
            continue;
        }
        root = cJSON_CreateObject();
        if (root == NULL || !build_entity_json(root, entity, state, avail, base, prefix, uid)) {
            cJSON_Delete(root);
            ok = false;
            break;
        }
        json = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        if (json == NULL) {
            ok = false;
            break;
        }
        ok = pd_ha_publish(topic, json, 1, 1);
        cJSON_free(json);
    }
    return ok;
}

bool pd_ext_ha_command(const char *suffix, const char *payload, size_t len)
{
    cJSON *root;               /* Command object. */
    breath_change_t change;    /* Validated change. */
    char error[96] = "";       /* Parse or apply error. */
    breath_result_t result;    /* Apply result. */

    if (suffix == NULL || strcmp(suffix, "/command") != 0 || payload == NULL) {
        return false;
    }
    root = cJSON_ParseWithLength(payload, len);
    if (root == NULL || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return true;
    }
    if (!breath_change_stock_ha(root, &change, error, sizeof(error))) {
        ESP_LOGW(TAG, "HA command ignored: %s", error[0] != '\0' ? error : "invalid command");
        cJSON_Delete(root);
        return true;
    }
    cJSON_Delete(root);
    result = breath_control_change(&change, false, error, sizeof(error));
    if (result.status >= BREATH_STATUS_BAD_REQUEST) {
        ESP_LOGW(TAG, "HA command ignored: %s", error[0] != '\0' ? error : breath_result_text(result));
    }
    if (breath_change_has_settings(&change)) {
        pd_ha_defer_flush();
    }
    return true;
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
    if (stage == PD_EXT_HA_TOPICS_BEFORE_RESTART && index == 0) {
        return "/command";
    }
    return NULL;
}

esp_err_t breath_ha_start(void)
{
    return ESP_OK; /* The shared publisher owns the transport. */
}
