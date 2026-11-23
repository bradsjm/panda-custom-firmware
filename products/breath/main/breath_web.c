/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath web extension: the heater additions of GET /api/info, the heater commands of POST /api/command, the
 * history and fault routes, and the stock /ws adapters. It parses every argument strictly and maps the owner result
 * to the contract status. Owner: Breath product. Contract: contract.md sections 7.2 and 7.3.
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
#include "breath_settings.h"
#include "breath_types.h"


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

/** Heater extension routes: the history page and the fault list. */
static const httpd_uri_t s_heater_routes[] = {
    {.uri = "/api/heater/history", .method = HTTP_GET, .handler = pd_ext_heater_history},
    {.uri = "/api/heater/faults", .method = HTTP_GET, .handler = pd_ext_heater_faults},
};

const httpd_uri_t *pd_ext_web_routes(size_t *count)
{
    if (count != NULL) {
        *count = sizeof(s_heater_routes) / sizeof(s_heater_routes[0]);
    }
    return s_heater_routes;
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

/** Appends the heater members of the features object and the family member of the document root. */
void pd_ext_info_json(cJSON *root, cJSON *features)
{
    if (features != NULL) {
        cJSON_AddBoolToObject(features, "audio", false);
        cJSON_AddBoolToObject(features, "logo", false);
        cJSON_AddBoolToObject(features, "ring", false);
        cJSON_AddBoolToObject(features, "light", false);
        cJSON_AddBoolToObject(features, "power", false);
        cJSON_AddBoolToObject(features, "touch", false);
        cJSON_AddBoolToObject(features, "heater", true);
    }
    cJSON_AddStringToObject(root, "family", BREATH_FAMILY_NAME);
}

bool pd_ext_command(const char *name, const cJSON *root, pd_ext_command_result_t *result)
{
    breath_change_t change; /* Validated change. */
    char error[96] = "";    /* Parse or apply error. */
    bool known = false;     /* Name belongs to this firmware. */

    if (!breath_change_native(name, root, &change, error, sizeof(error), &known)) {
        if (!known) {
            return false; /* The core answers 404. */
        }
        fail(result, 400u, error);
        return true;
    }
    set_result(result, breath_control_change(&change, true, error, sizeof(error)));
    if (!result->ok && error[0] != '\0') {
        snprintf(result->error, sizeof(result->error), "%s", error);
    }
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

char *pd_ext_legacy_ws_request(const char *payload, size_t len, bool *legacy)
{
    cJSON *root;                    /* Parsed frame. */
    const cJSON *settings;          /* Settings member. */
    const char *unsupported[] = {"wifi", "sta", "ap", "printer", "ha"}; /* Out-of-scope roots. */
    size_t i;                       /* Root index. */
    breath_change_t change;         /* Parsed change. */
    bool refused = false;           /* Stock member that this firmware refuses. */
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
        if (!breath_change_stock_ws(root, &change, err, sizeof(err), &refused)) {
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
        if (breath_control_change(&change, true, err, sizeof(err)).status >= BREATH_STATUS_BAD_REQUEST) {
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
    if (cJSON_IsObject(root) && cJSON_GetArraySize(root) == 0) {
        /* Only an empty object is the stock hello; an empty array or a scalar is not a legacy frame. */
        cJSON_Delete(root);
        if (legacy != NULL) {
            *legacy = true;
        }
        return pd_ext_legacy_ws_hello();
    }
    cJSON_Delete(root);
    return NULL;
}
