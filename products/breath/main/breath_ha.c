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
#include "esp_http_server.h"

#include "cJSON.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_ha_internal.h"

#include "breath_control.h"
#include "breath_legacy.h"
#include "breath_settings.h"
#include "breath_types.h"


/** Largest printer list that the heater scan route returns. */
#define BREATH_HA_SCAN_MAX 8

/** Fills a snapshot from the ownership adapter. */
static void get_snapshot(breath_snapshot_t *out)
{
    memset(out, 0, sizeof(*out));
    breath_control_snapshot(out);
}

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

/** Returns the stock mode word. */
static const char *mode_word(breath_mode_t mode)
{
    return mode == BREATH_MODE_ON ? "power on" : mode == BREATH_MODE_DRY ? "filament drying" : "auto mode";
}

/** Returns the stock preset word. */
static const char *preset_word(breath_dry_preset_t preset)
{
    return preset == BREATH_DRY_PETG ? "petg" : preset == BREATH_DRY_CUSTOM ? "custom" : "pla";
}

bool pd_ext_ha_state_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture)
{
    breath_snapshot_t snap; /* Heater state. */
    cJSON *heater;          /* Nested heater object. */
    breath_mode_t mode;     /* Effective mode. */

    (void)capture;
    if (root == NULL || settings == NULL) {
        return false;
    }
    get_snapshot(&snap);
    mode = snap.enabled ? snap.mode : snap.selected;
    if (!cJSON_AddBoolToObject(root, "work_on", snap.enabled) ||
        !cJSON_AddStringToObject(root, "mode", mode_word(mode)) ||
        !cJSON_AddStringToObject(root, "filament_drying_mode", preset_word(settings->heater.dry.preset)) ||
        !cJSON_AddNumberToObject(root, "target_temp", settings->heater.target_c) ||
        !cJSON_AddNumberToObject(root, "filter_temp", settings->heater.filter_trig_c) ||
        !cJSON_AddNumberToObject(root, "heater_temp", settings->heater.heat_trig_c) ||
        !cJSON_AddNumberToObject(root, "custom_temp", settings->heater.dry.custom_c) ||
        !cJSON_AddNumberToObject(root, "custom_timer", settings->heater.dry.custom_h) ||
        !cJSON_AddBoolToObject(root, "drying_running", snap.dry.running) ||
        !cJSON_AddNumberToObject(root, "drying_remaining_min",
                                 snap.dry.have_left ? (double)(snap.dry.left_s / 60u) : 0.0) ||
        !cJSON_AddNumberToObject(root, "printer_bind", 0) ||
        !cJSON_AddStringToObject(root, "printer_sn", "") ||
        !cJSON_AddStringToObject(root, "printer_ip", "") ||
        !cJSON_AddStringToObject(root, "printer_name", "")) {
        return false;
    }
    if (snap.chamber.valid) {
        if (cJSON_AddNumberToObject(root, "chamber_temp", snap.chamber.c) == NULL) {
            return false;
        }
    } else if (cJSON_AddNullToObject(root, "chamber_temp") == NULL) {
        return false;
    }
    heater = cJSON_AddObjectToObject(root, "heater");
    if (heater == NULL) {
        return false;
    }
    if (!cJSON_AddStringToObject(heater, "operating_state", breath_op_name(snap.op)) ||
        !cJSON_AddStringToObject(heater, "reason", breath_reason_name(snap.reason)) ||
        !cJSON_AddBoolToObject(heater, "heater_on", snap.heater_on) ||
        !cJSON_AddBoolToObject(heater, "blower_on", snap.blower_on) ||
        !cJSON_AddBoolToObject(heater, "fault", snap.fault.latched) ||
        !cJSON_AddStringToObject(heater, "fault_code", breath_fault_name(snap.fault.code) != NULL ?
                                                          breath_fault_name(snap.fault.code) : "none") ||
        !cJSON_AddNumberToObject(heater, "filter_used_h", snap.filter.used_valid ? snap.filter.used_h : 0.0) ||
        !cJSON_AddNumberToObject(heater, "filter_left_h", snap.filter.left_valid ? snap.filter.left_h : 0.0) ||
        !cJSON_AddNumberToObject(heater, "effective_target_c", snap.target.valid ? snap.target.eff_c : 0)) {
        return false;
    }
    if (snap.element.valid) {
        return cJSON_AddNumberToObject(heater, "element_temp", snap.element.c) != NULL;
    }
    return cJSON_AddNullToObject(heater, "element_temp") != NULL;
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

/** One stock or added discovery entity. */
typedef struct {
    const char *key;       /**< State key and discovery sub-path. */
    const char *component; /**< HA component. */
    const char *name;      /**< Entity name. */
    const char *topic;     /**< State key inside the state document, NULL for the root. */
} ha_entity_t;

/** Discovery entities: the stock set plus the added heater entities of contract 9. */
static const ha_entity_t k_entities[] = {
    {"chamber_temp", "sensor", "Chamber Temperature", NULL},
    {"work_on", "switch", "Work On", NULL},
    {"mode", "select", "Working Mode", NULL},
    {"filament_drying_mode", "select", "Filament Drying Mode", NULL},
    {"target_temp", "number", "Target Temperature", NULL},
    {"filter_temp", "number", "Filter Trigger Temperature", NULL},
    {"heater_temp", "number", "Heater Trigger Temperature", NULL},
    {"custom_temp", "number", "Custom Temperature", NULL},
    {"custom_timer", "number", "Custom Timer", NULL},
    {"drying_remaining_min", "sensor", "Drying Remaining Time", NULL},
    {"drying_running", "switch", "Drying Timer Running", NULL},
    {"printer_sn", "sensor", "Printer SN", NULL},
    {"printer_bind", "sensor", "Printer Bind Status", NULL},
    {"printer_ip", "sensor", "Printer IP", NULL},
    {"printer_name", "sensor", "Printer Name", NULL},
    {"element_temp", "sensor", "Element temperature", "heater.element_temp"},
    {"effective_target", "sensor", "Effective chamber target", "heater.effective_target_c"},
    {"operating_state", "sensor", "Operating state", "heater.operating_state"},
    {"fault", "binary_sensor", "Heater fault", "heater.fault"},
};

bool pd_ext_ha_discovery_publish(bool removal)
{
    char state[64]; /* State topic. */
    char mac[16];   /* Uppercase MAC. */
    char prefix[40];/* Stock unique-id prefix. */
    char topic[128];/* Discovery topic. */
    char avail[64]; /* Availability topic. */
    size_t i;       /* Entity index. */
    bool ok = true; /* Result. */

    pd_ha_topic(state, sizeof(state), "/state");
    pd_ha_topic(avail, sizeof(avail), "/availability");
    mac12(mac, sizeof(mac));
    snprintf(prefix, sizeof(prefix), "%s_%s", pd_product()->ha_id, mac);
    for (i = 0; i < sizeof(k_entities) / sizeof(k_entities[0]) && ok; i++) {
        const ha_entity_t *entity = &k_entities[i]; /* Entity. */
        cJSON *root;                                 /* Config document. */
        cJSON *device;                               /* Device block. */
        char *json;                                  /* Serialized config. */
        char uid[64];                                /* Stock unique id. */

        snprintf(uid, sizeof(uid), "%s_%s", prefix, entity->key);
        snprintf(topic, sizeof(topic), "homeassistant/%s/%s/%s/config", entity->component, prefix, entity->key);
        if (removal) {
            ok = pd_ha_publish(topic, "", 1, 1);
            continue;
        }
        root = cJSON_CreateObject();
        device = root != NULL ? cJSON_AddObjectToObject(root, "device") : NULL;
        if (root == NULL || device == NULL ||
            !pd_ha_add_str(root, "name", entity->name) ||
            !pd_ha_add_str(root, "unique_id", uid) ||
            !pd_ha_add_str(root, "state_topic", state) ||
            !pd_ha_add_str(root, "availability_topic", avail) ||
            !pd_ha_add_str(device, "identifiers", prefix) ||
            !pd_ha_add_str(device, "name", pd_product()->name) ||
            !pd_ha_add_str(device, "manufacturer", "BTT") ||
            !pd_ha_add_str(device, "model", "Panda Breath") ||
            !pd_ha_add_str(device, "sw_version", esp_app_get_description()->version)) {
            cJSON_Delete(root);
            ok = false;
            break;
        }
        if (entity->topic != NULL) {
            char template[64]; /* Value template. */
            snprintf(template, sizeof(template), "{{ value_json.%s }}", entity->topic);
            ok = pd_ha_add_str(root, "value_template", template);
        } else if (entity->key[0] != '\0' && entity->component[0] == 's') {
            char template[64]; /* Value template. */
            snprintf(template, sizeof(template), "{{ value_json.%s }}", entity->key);
            ok = pd_ha_add_str(root, "value_template", template);
        }
        if (entity->component[0] == 's' && strcmp(entity->component, "switch") == 0) {
            char command_topic[64]; /* Stock command topic. */
            pd_ha_topic(command_topic, sizeof(command_topic), "/command");
            ok = ok && pd_ha_add_str(root, "command_topic", command_topic) &&
                 pd_ha_add_str(root, "payload_on", "ON") && pd_ha_add_str(root, "payload_off", "OFF");
        }
        json = ok ? cJSON_PrintUnformatted(root) : NULL;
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
    cJSON *root;                 /* Command object. */
    const cJSON *item;           /* Member. */
    breath_request_t request;    /* Owner request. */
    breath_mode_t mode;          /* Parsed mode. */

    if (suffix == NULL || strcmp(suffix, "/command") != 0 || payload == NULL) {
        return false;
    }
    root = cJSON_ParseWithLength(payload, len);
    if (root == NULL || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return true;
    }
    memset(&request, 0, sizeof(request));
    item = cJSON_GetObjectItemCaseSensitive(root, "work_on");
    if (item != NULL) {
        request.cmd = BREATH_CMD_ENABLE;
        request.enable = cJSON_IsString(item) ? strcmp(item->valuestring, "ON") == 0 : cJSON_IsTrue(item);
        (void)breath_control_request(&request);
    }
    item = cJSON_GetObjectItemCaseSensitive(root, "mode");
    if (cJSON_IsString(item) && item->valuestring != NULL) {
        mode = strcmp(item->valuestring, "power on") == 0 ? BREATH_MODE_ON
               : strcmp(item->valuestring, "filament drying") == 0 ? BREATH_MODE_DRY : BREATH_MODE_AUTO;
        request = (breath_request_t){0};
        request.cmd = BREATH_CMD_MODE;
        request.mode = mode;
        request.enable = true;
        (void)breath_control_request(&request);
    }
    item = cJSON_GetObjectItemCaseSensitive(root, "drying_running");
    if (item != NULL) {
        request = (breath_request_t){0};
        request.cmd = (cJSON_IsString(item) ? strcmp(item->valuestring, "ON") == 0 : cJSON_IsTrue(item))
                          ? BREATH_CMD_DRYING_START : BREATH_CMD_DRYING_STOP;
        (void)breath_control_request(&request);
    }
    item = cJSON_GetObjectItemCaseSensitive(root, "filter_reset");
    if (cJSON_IsTrue(item)) {
        request = (breath_request_t){0};
        request.cmd = BREATH_CMD_FILTER_RESET;
        (void)breath_control_request(&request);
    }
    item = cJSON_GetObjectItemCaseSensitive(root, "fault_clear");
    if (cJSON_IsTrue(item)) {
        const cJSON *ack = cJSON_GetObjectItemCaseSensitive(root, "ack"); /* Welded acknowledgement. */
        request = (breath_request_t){0};
        request.cmd = BREATH_CMD_FAULT_CLEAR;
        request.ack = cJSON_IsTrue(ack);
        (void)breath_control_request(&request);
    }
    cJSON_Delete(root);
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

esp_err_t pd_ext_printers(httpd_req_t *req)
{
    char body[96]; /* Static response body. */

    if (req == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(body, sizeof(body), "{\"printers\":[],\"busy\":false}");
    return httpd_resp_sendstr(req, body);
}
