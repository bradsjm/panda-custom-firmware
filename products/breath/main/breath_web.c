/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath web extension: GET /api/probe, the heater additions of GET /api/info, and the four probe commands
 * of POST /api/command. It parses every argument strictly and maps the owner result to the contract status.
 * Owner: Breath product. Contract: contract.md sections 7.1, 7.2, and 7.3, amendment A8.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"

#include "pd.h"
#include "pd_ext.h"

#include "breath_board.h"
#include "breath_control.h"
#include "breath_history.h"
#include "breath_legacy.h"
#include "breath_native_json.h"
#include "breath_persist.h"
#include "breath_probe_json.h"
#include "breath_settings.h"
#include "breath_types.h"


/** Static report buffer. The HTTP server runs one handler at a time. */
static char s_report[BREATH_REPORT_CAPACITY];
/** Static snapshot that the report is rendered from. The HTTP server runs one handler at a time. */
static breath_probe_snapshot_t s_snapshot;

/** Largest history page accepted from a client. */
#define BREATH_WEB_PAGE_MAX 120

/** Fills a snapshot from the integrated output owner. */
static void get_snapshot(breath_snapshot_t *out)
{
    memset(out, 0, sizeof(*out));
    breath_control_snapshot(out);
}

/** Sends one owned JSON document; a NULL document answers 503. */
static esp_err_t send_json(httpd_req_t *req, char *json)
{
    esp_err_t err; /* Send result. */

    if (json == NULL) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_sendstr(req, "heater state is unavailable");
    }
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    err = httpd_resp_sendstr(req, json);
    cJSON_free(json);
    return err;
}

/** Serializes one owned cJSON tree, releases the tree, and sends the string (finding F15). */
static esp_err_t send_json_root(httpd_req_t *req, cJSON *root)
{
    char *json;      /* Serialized document, owned by send_json. */
    esp_err_t err;   /* Send result. */

    if (root == NULL) {
        return send_json(req, NULL);
    }
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    err = send_json(req, json);
    return err;
}

/** Reads one unsigned query parameter. */
static bool query_uint(httpd_req_t *req, const char *name, uint32_t lo, uint32_t hi, uint32_t *out)
{
    char raw[16]; /* Raw value. */
    size_t len = httpd_req_get_url_query_len(req) + 1; /* Query length. */
    char *query;  /* Decoded query. */
    bool ok = false; /* Result. */
    char *end = NULL; /* Parse end. */
    unsigned long parsed; /* Parsed number. */

    if (len <= 1 || len > 256) {
        *out = lo;
        return len == 1;
    }
    query = malloc(len);
    if (query == NULL) {
        return false;
    }
    if (httpd_req_get_url_query_str(req, query, len) == ESP_OK &&
        httpd_query_key_value(query, name, raw, sizeof(raw)) == ESP_OK) {
        parsed = strtoul(raw, &end, 10);
        ok = end != raw && *end == '\0' && parsed >= lo && parsed <= hi;
        if (ok) {
            *out = (uint32_t)parsed;
        }
    } else {
        *out = lo;
        ok = true;
    }
    free(query);
    return ok;
}

esp_err_t pd_ext_heater_history(httpd_req_t *req)
{
    static breath_history_page_t page; /* Copied page; the HTTP server runs one handler at a time. */
    cJSON *root;                       /* Document root. */
    uint32_t after = 0;                /* Cursor. */
    uint32_t limit = BREATH_WEB_PAGE_MAX; /* Page bound. */

    if (!query_uint(req, "after", 0u, UINT32_MAX, &after) || !query_uint(req, "limit", 0u, BREATH_WEB_PAGE_MAX,
                                                                         &limit)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "after or limit is invalid");
    }
    if (limit == 0u) {
        limit = BREATH_WEB_PAGE_MAX;
    }
    memset(&page, 0, sizeof(page));
    (void)breath_control_history_page(after, limit, &page);
    root = cJSON_CreateObject();
    if (root == NULL || !breath_native_history_json(root, &page)) {
        cJSON_Delete(root);
        return send_json(req, NULL);
    }
    return send_json_root(req, root);
}

esp_err_t pd_ext_heater_faults(httpd_req_t *req)
{
    static breath_faults_record_t record; /* Copied fault record; the HTTP server runs one handler at a time. */
    breath_snapshot_t snap;               /* Live latch. */
    cJSON *root;                          /* Document root. */

    memset(&record, 0, sizeof(record));
    if (!breath_control_faults(&record)) {
        return send_json(req, NULL);
    }
    get_snapshot(&snap);
    root = cJSON_CreateObject();
    if (root == NULL || !breath_native_faults_json(root, &record, &snap)) {
        cJSON_Delete(root);
        return send_json(req, NULL);
    }
    return send_json_root(req, root);
}

/** Returns true for the four LED GPIOs that the probe accepts. */
static bool led_gpio_valid(int gpio)
{
    return gpio == BREATH_PIN_LED_DRY || gpio == BREATH_PIN_LED_ON || gpio == BREATH_PIN_LED_AUTO ||
           gpio == BREATH_PIN_LED_POWER;
}

/** Fills a failure result with a fixed text. */
static void fail(pd_ext_command_result_t *result, unsigned status, const char *text)
{
    result->ok = false;
    result->status = status;
    snprintf(result->error, sizeof(result->error), "%s", text);
}

/** Fills the result from one owner result. */
static void set_result(pd_ext_command_result_t *result, breath_result_t owner)
{
    result->ok = owner.status < BREATH_STATUS_BAD_REQUEST;
    result->status = (unsigned)owner.status;
    snprintf(result->error, sizeof(result->error), "%s", breath_result_text(owner));
}

/**
 * Rejects an unknown or duplicate member of a command document. allowed includes "cmd". Returns true when the
 * document has exactly one occurrence of each member and no other member.
 */
static bool keys_exact(const cJSON *root, const char *const allowed[], size_t count, char *error, size_t error_len)
{
    const cJSON *item; /* Member under test. */

    if (!cJSON_IsObject(root)) {
        snprintf(error, error_len, "the command must be a JSON object");
        return false;
    }
    for (item = root->child; item != NULL; item = item->next) {
        size_t matched = 0;   /* Allowed names that match. */
        unsigned occurrences = 0; /* Occurrences of this name. */
        const cJSON *scan;    /* Duplicate scan. */
        size_t i;             /* Allowed-name index. */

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

/** Reads an optional or required integer argument within a range. */
static bool read_uint(const cJSON *root, const char *name, bool required, uint32_t default_value, uint32_t min,
                      uint32_t max, uint32_t *out, char *error, size_t error_len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, name); /* Member under test. */
    double value;                                                     /* Numeric value. */

    if (item == NULL) {
        if (required) {
            snprintf(error, error_len, "%s is required", name);
            return false;
        }
        *out = default_value;
        return true;
    }
    if (!cJSON_IsNumber(item)) {
        snprintf(error, error_len, "%s must be an integer", name);
        return false;
    }
    value = item->valuedouble;
    if (!isfinite(value) || value < (double)min || value > (double)max || value != floor(value)) {
        snprintf(error, error_len, "%s must be an integer from %u to %u", name, (unsigned)min, (unsigned)max);
        return false;
    }
    *out = (uint32_t)value;
    return true;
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

esp_err_t pd_ext_probe(httpd_req_t *req)
{
    size_t written = 0; /* Document length. */

    breath_control_get(&s_snapshot);
    if (!breath_probe_render(&s_snapshot, s_report, sizeof(s_report), &written)) {
        /* The renderer wrote no document: never send partial JSON. */
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "text/plain");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        return httpd_resp_sendstr(req, "probe report is larger than the report buffer");
    }
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, s_report, (ssize_t)written);
}

void pd_ext_info_json(pd_ext_info_stage_t stage, cJSON *object)
{
    if (stage == PD_EXT_INFO_FEATURES) {
        cJSON_AddBoolToObject(object, "audio", false);
        cJSON_AddBoolToObject(object, "logo", false);
        cJSON_AddBoolToObject(object, "ring", false);
    } else if (stage == PD_EXT_INFO_FIELDS) {
        cJSON_AddStringToObject(object, "family", BREATH_FAMILY_NAME);
        cJSON_AddNumberToObject(object, "probe_schema_version", BREATH_PROBE_SCHEMA_VERSION);
        cJSON_AddStringToObject(object, "probe_api", BREATH_PROBE_ROUTE);
        cJSON_AddNumberToObject(object, "app_slot_bytes", BREATH_APP_SLOT_BYTES);
    } else if (stage == PD_EXT_INFO_FAMILY) {
        cJSON_AddBoolToObject(object, "light", false);
        cJSON_AddBoolToObject(object, "power", false);
        cJSON_AddBoolToObject(object, "touch", false);
        cJSON_AddBoolToObject(object, "heater", true);
        cJSON_AddBoolToObject(object, "probe", true);
    }
}

bool pd_ext_command(const char *name, const cJSON *root, pd_ext_command_result_t *result)
{
    breath_request_t request; /* Owner request under construction. */
    char error[96] = "";      /* Parse error. */
    uint32_t value;           /* Integer argument. */
    bool on;                  /* Boolean argument. */

    memset(&request, 0, sizeof(request));
    if (strcmp(name, "probe_led") == 0) {
        static const char *const allowed[] = {"cmd", "gpio", "duration_ms"}; /* Exact member set. */

        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        if (!read_uint(root, "gpio", true, 0u, 0u, 255u, &value, error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        if (!led_gpio_valid((int)value)) {
            fail(result, 400u, "gpio must be 4, 5, 6, or 21");
            return true;
        }
        request.gpio = (int)value;
        if (!read_uint(root, "duration_ms", false, BREATH_LED_DEFAULT_MS, BREATH_LED_MIN_MS, BREATH_LED_MAX_MS,
                       &request.duration_ms, error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        request.kind = BREATH_REQUEST_LED;
    } else if (strcmp(name, "probe_blower") == 0) {
        if (!read_bool(root, "on", &on, error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        if (on) {
            static const char *const allowed_on[] = {"cmd", "on", "duration_ms"}; /* Members of an on request. */

            if (!keys_exact(root, allowed_on, sizeof(allowed_on) / sizeof(allowed_on[0]), error, sizeof(error))) {
                fail(result, 400u, error);
                return true;
            }
            if (!read_uint(root, "duration_ms", false, BREATH_BLOWER_DEFAULT_MS, BREATH_BLOWER_MIN_MS,
                           BREATH_BLOWER_MAX_MS, &request.duration_ms, error, sizeof(error))) {
                fail(result, 400u, error);
                return true;
            }
        } else {
            static const char *const allowed_off[] = {"cmd", "on"}; /* Members of an off request. */

            if (!keys_exact(root, allowed_off, sizeof(allowed_off) / sizeof(allowed_off[0]), error, sizeof(error))) {
                fail(result, 400u, error);
                return true;
            }
        }
        request.kind = BREATH_REQUEST_BLOWER;
        request.on = on;
    } else if (strcmp(name, "probe_heater_pulse") == 0) {
        static const char *const allowed[] = {"cmd", "duration_ms", "target_c"}; /* Exact member set. */

        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        if (!read_uint(root, "duration_ms", true, 0u, BREATH_HEATER_MIN_MS, BREATH_HEATER_MAX_MS,
                       &request.duration_ms, error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        if (cJSON_GetObjectItemCaseSensitive(root, "target_c") != NULL &&
            !read_uint(root, "target_c", true, 0u, BREATH_HEATER_TARGET_MIN_C, BREATH_HEATER_TARGET_MAX_C,
                       &request.target_c, error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        request.kind = BREATH_REQUEST_HEATER;
    } else if (strcmp(name, "probe_stop") == 0) {
        static const char *const allowed[] = {"cmd"}; /* Exact member set. */

        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        request.kind = BREATH_REQUEST_STOP;
    } else if (strcmp(name, "heater_mode") == 0) {
        static const char *const allowed[] = {"cmd", "mode", "rearm"}; /* Exact member set. */
        const cJSON *mode = cJSON_GetObjectItemCaseSensitive(root, "mode"); /* Mode member. */
        const cJSON *rearm = cJSON_GetObjectItemCaseSensitive(root, "rearm"); /* Rearm member. */

        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        if (!cJSON_IsString(mode) || mode->valuestring == NULL) {
            fail(result, 400u, "mode must be a string");
            return true;
        }
        if (strcmp(mode->valuestring, "auto") == 0) {
            request.mode = BREATH_MODE_AUTO;
        } else if (strcmp(mode->valuestring, "on") == 0) {
            request.mode = BREATH_MODE_ON;
        } else if (strcmp(mode->valuestring, "dry") == 0) {
            request.mode = BREATH_MODE_DRY;
        } else if (strcmp(mode->valuestring, "off") == 0) {
            request.mode = BREATH_MODE_OFF;
        } else {
            fail(result, 400u, "mode must be auto, on, dry, or off");
            return true;
        }
        if (rearm != NULL && !cJSON_IsBool(rearm)) {
            fail(result, 400u, "rearm must be a boolean");
            return true;
        }
        request.cmd = BREATH_CMD_MODE;
        request.rearm = cJSON_IsTrue(rearm);
        request.enable = request.mode != BREATH_MODE_OFF;
    } else if (strcmp(name, "heater_enable") == 0) {
        static const char *const allowed[] = {"cmd", "on"}; /* Exact member set. */

        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        if (!read_bool(root, "on", &on, error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        request.cmd = BREATH_CMD_ENABLE;
        request.enable = on;
    } else if (strcmp(name, "drying_start") == 0) {
        static const char *const allowed[] = {"cmd"}; /* Exact member set. */

        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        request.cmd = BREATH_CMD_DRYING_START;
    } else if (strcmp(name, "drying_stop") == 0) {
        static const char *const allowed[] = {"cmd"}; /* Exact member set. */

        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        request.cmd = BREATH_CMD_DRYING_STOP;
    } else if (strcmp(name, "filter_reset") == 0) {
        static const char *const allowed[] = {"cmd"}; /* Exact member set. */

        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        request.cmd = BREATH_CMD_FILTER_RESET;
    } else if (strcmp(name, "fault_clear") == 0) {
        static const char *const allowed[] = {"cmd", "ack"}; /* Exact member set. */
        const cJSON *ack = cJSON_GetObjectItemCaseSensitive(root, "ack"); /* Acknowledgement member. */

        if (!keys_exact(root, allowed, sizeof(allowed) / sizeof(allowed[0]), error, sizeof(error))) {
            fail(result, 400u, error);
            return true;
        }
        if (ack != NULL && !cJSON_IsBool(ack)) {
            fail(result, 400u, "ack must be a boolean");
            return true;
        }
        request.cmd = BREATH_CMD_FAULT_CLEAR;
        request.ack = cJSON_IsTrue(ack);
    } else {
        return false; /* The core answers 404. */
    }
    set_result(result, breath_control_request(&request));
    return true;
}

/** Builds the settings-root snapshot with the core language and app version. */
char *pd_ext_legacy_ws_hello(void)
{
    pd_settings_t settings; /* Current settings. */
    breath_snapshot_t snap; /* Current heater state. */
    cJSON *root;            /* Document root. */
    char *json;             /* Serialized document. */
    const esp_app_desc_t *desc = esp_app_get_description(); /* Running application. */

    pd_settings_get(&settings);
    get_snapshot(&snap);
    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    if (!breath_legacy_settings_json_ex(root, &settings.heater, &snap, settings.lang,
                                        desc != NULL ? desc->version : "")) {
        cJSON_Delete(root);
        return NULL;
    }
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

/** Builds the 1 Hz settings-root push. */
char *pd_ext_legacy_ws_push(void)
{
    breath_snapshot_t snap; /* Current heater state. */
    cJSON *root;            /* Document root. */
    char *json;             /* Serialized document. */

    get_snapshot(&snap);
    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    if (!breath_legacy_status_json(root, &snap)) {
        cJSON_Delete(root);
        return NULL;
    }
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

/** Applies one parsed stock settings patch through the shared settings record and the owner. */
static bool apply_legacy_patch(const breath_legacy_patch_t *patch, char *err, size_t err_len)
{
    cJSON *root = cJSON_CreateObject(); /* Settings patch root. */
    cJSON *heater;                      /* Heater member. */
    uint32_t mask = 0;                  /* Changed groups. */
    esp_err_t res;                      /* Apply result. */
    breath_request_t request;           /* Runtime request. */
    breath_snapshot_t snap;             /* Current state for a missing member. */
    bool have_request = patch->have_mode || patch->have_enable; /* One mode request is present. */

    /* The mode request is built before any write: a refused combined frame must not apply the target either. */
    if (have_request) {
        get_snapshot(&snap);
        if (!breath_legacy_mode_request(patch, &snap, &request)) {
            snprintf(err, err_len, "%s", "work_on false with isrunning 1 is not supported");
            return false;
        }
    }

    heater = root != NULL ? cJSON_AddObjectToObject(root, "heater") : NULL;
    if (heater == NULL) {
        cJSON_Delete(root);
        snprintf(err, err_len, "%s", "out of memory");
        return false;
    }
    if (patch->have_target) {
        cJSON_AddNumberToObject(heater, "target_c", patch->target_c);
    }
    if (cJSON_GetArraySize(heater) == 0) {
        cJSON_Delete(root);
    } else {
        char *text = cJSON_PrintUnformatted(root); /* Patch text. */
        cJSON_Delete(root);
        if (text == NULL) {
            snprintf(err, err_len, "%s", "out of memory");
            return false;
        }
        res = pd_settings_apply_json(text, strlen(text), true, &mask, err, err_len);
        cJSON_free(text);
        if (res != ESP_OK) {
            return false;
        }
    }
    if (have_request) {
        breath_result_t result = breath_control_request(&request); /* Owner result. */
        if (result.status >= BREATH_STATUS_BAD_REQUEST) {
            snprintf(err, err_len, "%s", breath_result_text(result));
            return false;
        }
    }
    if (patch->have_running) {
        request = (breath_request_t){0};
        request.cmd = patch->running ? BREATH_CMD_DRYING_START : BREATH_CMD_DRYING_STOP;
        breath_result_t result = breath_control_request(&request); /* Owner result. */
        if (result.status >= BREATH_STATUS_BAD_REQUEST) {
            snprintf(err, err_len, "%s", breath_result_text(result));
            return false;
        }
    }
    return true;
}

char *pd_ext_legacy_ws_request(const char *payload, size_t len, bool *legacy)
{
    cJSON *root;                    /* Parsed frame. */
    const cJSON *settings;          /* Settings member. */
    const char *unsupported[] = {"wifi", "sta", "ap", "printer", "ha"}; /* Out-of-scope roots. */
    size_t i;                       /* Root index. */
    breath_legacy_patch_t patch;    /* Parsed patch. */
    char err[96] = "";              /* Reason. */
    cJSON *reply;                   /* Reply root. */
    char *json;                     /* Serialized reply. */

    if (legacy != NULL) {
        *legacy = false;
    }
    if (payload == NULL || len == 0 || len > 1024) {
        return NULL;
    }
    root = cJSON_ParseWithLength(payload, len);
    if (root == NULL) {
        return NULL;
    }
    settings = cJSON_GetObjectItemCaseSensitive(root, "settings");
    if (settings != NULL) {
        if (legacy != NULL) {
            *legacy = true;
        }
        if (!breath_legacy_settings_patch(root, &patch, err, sizeof(err))) {
            reply = cJSON_CreateObject();
            if (reply == NULL) {
                cJSON_Delete(root);
                return NULL;
            }
            breath_legacy_unsupported_json(reply, "settings");
            cJSON_Delete(root);
            json = cJSON_PrintUnformatted(reply);
            cJSON_Delete(reply);
            return json;
        }
        if (!apply_legacy_patch(&patch, err, sizeof(err))) {
            reply = cJSON_CreateObject();
            if (reply == NULL) {
                cJSON_Delete(root);
                return NULL;
            }
            breath_legacy_unsupported_json(reply, "settings");
            cJSON_Delete(root);
            json = cJSON_PrintUnformatted(reply);
            cJSON_Delete(reply);
            return json;
        }
        cJSON_Delete(root);
        return pd_ext_legacy_ws_hello();
    }
    for (i = 0; i < sizeof(unsupported) / sizeof(unsupported[0]); i++) {
        if (cJSON_GetObjectItemCaseSensitive(root, unsupported[i]) != NULL) {
            reply = cJSON_CreateObject();
            if (reply == NULL) {
                cJSON_Delete(root);
                return NULL;
            }
            breath_legacy_unsupported_json(reply, unsupported[i]);
            if (legacy != NULL) {
                *legacy = true;
            }
            json = cJSON_PrintUnformatted(reply);
            cJSON_Delete(reply);
            cJSON_Delete(root);
            return json;
        }
    }
    if (cJSON_GetArraySize(root) == 0) {
        cJSON_Delete(root);
        if (legacy != NULL) {
            *legacy = true;
        }
        return pd_ext_legacy_ws_hello();
    }
    cJSON_Delete(root);
    return NULL;
}
