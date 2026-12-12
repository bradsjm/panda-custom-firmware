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
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_web_internal.h"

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

/** Sends one owned JSON document; a NULL document answers 503 with the JSON error document. */
static esp_err_t send_json(httpd_req_t *req, char *json)
{
    if (json == NULL) {
        return pd_web_send_error(req, "503 Service Unavailable", "heater state is unavailable");
    }
    return pd_web_send_json_owned(req, "200 OK", json);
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

/** Reads each optional history parameter once. The caller supplies defaults for omitted parameters. */
static bool history_query(httpd_req_t *req, uint32_t *after, uint32_t *limit)
{
    char query[sizeof("after=4294967295&limit=0000000120")]; /**< Both keys and ten digits per value. */
    const char *p = query; /**< Start of the next parameter. */
    bool have_after = false; /**< Cursor already supplied. */
    bool have_limit = false; /**< Page size already supplied. */

    if (httpd_req_get_url_query_len(req) == 0) {
        return true;
    }
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        return false;
    }
    for (;;) {
        bool cursor = strncmp(p, "after=", 6) == 0; /**< Both keys including the equals sign are six bytes. */
        uint64_t value = 0; /**< Ten decimal digits fit before the uint32_t range check. */
        unsigned digits = 0; /**< Number of digits in this value. */

        if (!cursor && strncmp(p, "limit=", 6) != 0) {
            return false;
        }
        p += 6;
        while (*p >= '0' && *p <= '9' && digits < 10) {
            value = value * 10 + (*p++ - '0');
            digits++;
        }
        if (!digits || value > UINT32_MAX || (cursor ? have_after : have_limit)) {
            return false;
        }
        if (cursor) {
            *after = (uint32_t)value;
            have_after = true;
        } else {
            if (value == 0 || value > BREATH_WEB_PAGE_MAX) {
                return false;
            }
            *limit = (uint32_t)value;
            have_limit = true;
        }
        if (*p == '\0') {
            return true;
        }
        if (*p++ != '&') {
            return false;
        }
    }
}

/** Heater route handlers, defined below. Static: the core reaches them only through pd_ext_web_routes(). */
static esp_err_t heater_history(httpd_req_t *req);
static esp_err_t heater_faults(httpd_req_t *req);

/** Heater extension routes: the history page and the fault list. */
static const httpd_uri_t s_heater_routes[] = {
    {.uri = "/api/heater/history", .method = HTTP_GET, .handler = heater_history},
    {.uri = "/api/heater/faults", .method = HTTP_GET, .handler = heater_faults},
};

const httpd_uri_t *pd_ext_web_routes(size_t *count)
{
    if (count != NULL) {
        *count = sizeof(s_heater_routes) / sizeof(s_heater_routes[0]);
    }
    return s_heater_routes;
}

/** Serves GET /api/heater/history. Static: the core reaches it only through pd_ext_web_routes(). */
static esp_err_t heater_history(httpd_req_t *req)
{
    static breath_history_page_t page; /**< The HTTP task owns the page and response until the send returns. */
    static char json[81 + 61 * BREATH_WEB_PAGE_MAX]; /**< 80 bytes of framing, NUL and 61 per widest point with comma. */
    uint32_t after = 0; /**< Default cursor. */
    uint32_t limit = BREATH_WEB_PAGE_MAX; /**< Default page size. */
    size_t len; /**< Complete JSON length. */

    if (!history_query(req, &after, &limit)) {
        return pd_web_send_error(req, "400 Bad Request", "after or limit is invalid");
    }
    if (!breath_control_ready()) {
        return send_json(req, NULL);
    }
    (void)breath_control_history_page(after, limit, &page);
    len = breath_native_history_json(json, sizeof(json), &page);
    if (!len) {
        return pd_web_send_error(req, "500 Internal Server Error", "cannot encode heater history");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, len);
}

/** Serves GET /api/heater/faults. Static: the core reaches it only through pd_ext_web_routes(). */
static esp_err_t heater_faults(httpd_req_t *req)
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
    /* Task-private scratch: only the httpd task calls this function, so no lock is needed. */
    static pd_settings_t settings;
    /* Task-private scratch: only the httpd task calls this function, so no lock is needed. */
    static breath_snapshot_t snap;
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
    /* Task-private scratch: only the httpd task calls this function, so no lock is needed. */
    static breath_snapshot_t snap;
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

/** Builds one unsupported-root reply for the parsed frame, frees the frame, and returns the serialized reply. */
static char *unsupported_reply(cJSON *root, const char *name)
{
    cJSON *reply = cJSON_CreateObject(); /* Reply root. */
    char *json;                          /* Serialized reply. */

    if (reply == NULL) {
        cJSON_Delete(root);
        return NULL;
    }
    breath_legacy_unsupported_json(reply, name);
    cJSON_Delete(root);
    json = cJSON_PrintUnformatted(reply);
    cJSON_Delete(reply);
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
            return unsupported_reply(root, "settings");
        }
        if (breath_control_change(&change, true, err, sizeof(err)).status >= BREATH_STATUS_BAD_REQUEST) {
            return unsupported_reply(root, "settings");
        }
        cJSON_Delete(root);
        return pd_ext_legacy_ws_hello();
    }
    for (i = 0; i < sizeof(unsupported) / sizeof(unsupported[0]); i++) {
        if (cJSON_GetObjectItemCaseSensitive(root, unsupported[i]) != NULL) {
            if (legacy != NULL) {
                *legacy = true;
            }
            return unsupported_reply(root, unsupported[i]);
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
