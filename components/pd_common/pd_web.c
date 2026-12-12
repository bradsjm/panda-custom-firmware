/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Web server module: embedded UI, JSON API, WebSocket push, captive redirects, and OTA.
 * Owner: web. Contract: pd.h "Web server, API, WebSocket, OTA" and docs/API.md.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "sdkconfig.h"

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_chip_info.h"
#include "esp_err.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_web_internal.h"
#include "pd_ota_check.h"

#if defined(PD_FAMILY_HEATER) && !CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT
#error "The heater build needs CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT for stock chat clients"
#endif

/** First byte of the gzip-compressed UI image embedded from www/index.html.gz. Both families embed it. */
extern const uint8_t index_html_gz_start[] asm("_binary_index_html_gz_start");
/** One past the last byte of the gzip-compressed UI image. */
extern const uint8_t index_html_gz_end[] asm("_binary_index_html_gz_end");

/** Log tag of this module. */
static const char *TAG = "ps_web";

/** Largest accepted settings request body in bytes. */
#define PD_WEB_BODY_MAX 4096
/** Largest accepted command request body in bytes. */
#define PD_WEB_CMD_MAX 1024
/** Size of the OTA receive buffer in bytes. */
#define PD_WEB_OTA_BUF 4096
/** Size of one UI flash chunk in bytes. */
#define PD_WEB_UI_CHUNK 1024
/** Size of one diagnostics flash read in bytes. */
#define PD_WEB_DIAG_CHUNK 1024
/** Largest number of Wi-Fi scan results returned by the API. */
#define PD_WEB_SCAN_MAX 20
/** Largest number of discovered printers returned by the API. */
#define PD_WEB_PRINTER_MAX 8
/** HTTP status of an unknown command: 400 on the light family (unchanged wire), 404 on the power and heater families. */
#ifdef PD_FAMILY_LIGHT
#define PD_WEB_UNKNOWN_COMMAND_STATUS 400u
#else
#define PD_WEB_UNKNOWN_COMMAND_STATUS 404u
#endif
/** Number of entries in the shared event log. */
#define PD_WEB_LOG_MAX 32
/** Number of consecutive receive timeouts tolerated before an OTA body is rejected. */
#define PD_WEB_RECV_RETRIES 5
/** Longest time to receive a settings or command body, in milliseconds. */
#define PD_WEB_BODY_MS 5000
/** Longest time one HTTP or WebSocket send may wait for a stalled peer, in seconds. */
#define PD_WEB_SEND_TIMEOUT_S 2
/** Delay before a restart requested by the API or OTA, in milliseconds. */
#define PD_WEB_RESTART_MS 1500

/** Period of the liveness check in milliseconds. */
#define PD_WEB_LIVE_PERIOD_MS 10000
/** Longest time the HTTP server task may run no queued work before the check restarts the chip, in milliseconds. */
#define PD_WEB_LIVE_LIMIT_MS 60000
/** Time after which safe mode restarts into normal mode when no OTA upload runs, in milliseconds. */
#define PD_WEB_SAFE_LIMIT_MS 600000

/** Running HTTP server handle, NULL before pd_web_start(). */
static httpd_handle_t s_server;
/** The upload and a forced hang restart exclude each other. Either also pauses WebSocket pushes. */
static atomic_bool s_ota_busy;
/** Millisecond time (low 32 bits) when the liveness work item last ran in the HTTP server task. */
static _Atomic uint32_t s_live_ran_ms;
/** True after the first liveness work item ran in the HTTP server task. */
static atomic_bool s_live_seen;
/** Millisecond time (low 32 bits) when the liveness check started. */
static uint32_t s_live_start_ms;
/** True when the liveness check also enforces the 10 minute safe-mode limit. */
static bool s_live_safe;
/** Periodic liveness timer, NULL until the check starts. */
static esp_timer_handle_t s_live_timer;

/** Wire names of the event log levels, indexed by pd_log_level_t. */
static const char *const s_log_level_names[] = {"info", "warn", "error"};

/* ------------------------------------------------------------------------------------------
 * Small JSON helpers
 * ---------------------------------------------------------------------------------------- */

/** Returns the wire name of a log level. */
static const char *log_level_name(pd_log_level_t level)
{
    /* Number of level names in the table. */
    const size_t count = sizeof(s_log_level_names) / sizeof(s_log_level_names[0]);

    return ((unsigned)level < count) ? s_log_level_names[level] : "info";
}

/** Adds a string member, substituting an empty string for NULL. */
static void add_string(cJSON *object, const char *name, const char *value)
{
    cJSON_AddStringToObject(object, name, value != NULL ? value : "");
}

/** Returns false on an incomplete array so the caller can retry without losing events. */
static bool add_events(cJSON *root, const pd_event_t *events, size_t count)
{
    /* Array that receives the event records. */
    cJSON *array = cJSON_AddArrayToObject(root, "events");
    /* Loop index over the event records. */
    size_t i;

    if (array == NULL) {
        return false;
    }
    for (i = 0; i < count; i++) {
        /* One event record. */
        cJSON *item = cJSON_CreateObject();

        if (item == NULL || !cJSON_AddNumberToObject(item, "t", (double)events[i].uptime_s) ||
            !cJSON_AddStringToObject(item, "level", log_level_name(events[i].level)) ||
            !cJSON_AddStringToObject(item, "msg", events[i].msg) || !cJSON_AddItemToArray(array, item)) {
            cJSON_Delete(item);
            return false;
        }
    }
    return true;
}

/** Adds the changed settings groups of a change mask to a JSON object. */
static void add_changed_groups(cJSON *root, uint32_t mask)
{
    /* Array that receives the group names. */
    cJSON *array = cJSON_AddArrayToObject(root, "changed");
    /* Loop index over the change group table. */
    size_t i;
    /* Number of rows in the family change-group table. */
    size_t count = 0;
    /* The family change-group table. */
    const pd_ext_change_group_t *groups = pd_ext_change_groups(&count);

    if (array == NULL || groups == NULL) {
        return;
    }
    for (i = 0; i < count; i++) {
        if ((mask & groups[i].mask) != 0) {
            /* Group name added to the response. */
            cJSON *name = cJSON_CreateString(groups[i].name);

            if (name != NULL) {
                cJSON_AddItemToArray(array, name);
            }
        }
    }
}

/** Logs the names of the committed settings groups to the serial console. Never logs values. */
static void log_changed_groups(uint32_t mask)
{
    /* Group names joined by spaces. */
    char names[64] = "";
    /* Loop index over the change group table. */
    size_t i;
    /* Number of rows in the family change-group table. */
    size_t count = 0;
    /* The family change-group table. */
    const pd_ext_change_group_t *groups = pd_ext_change_groups(&count);

    if (groups == NULL) {
        return;
    }
    for (i = 0; i < count; i++) {
        if ((mask & groups[i].mask) != 0) {
            snprintf(names + strlen(names), sizeof(names) - strlen(names), " %s", groups[i].name);
        }
    }
    ESP_LOGI(TAG, "settings saved, changed:%s", names[0] != '\0' ? names : " none");
}

/* ------------------------------------------------------------------------------------------
 * Response helpers
 * ---------------------------------------------------------------------------------------- */

/** Sends a JSON error document with the given HTTP status line. */
/** Sends the shared JSON response headers: the status line, the JSON type, and no caching. */
static void json_headers(httpd_req_t *req, const char *status)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
}

esp_err_t pd_web_send_error(httpd_req_t *req, const char *status, const char *message)
{
    /* Error document under construction. */
    cJSON *root = cJSON_CreateObject();
    /* Serialized error document. */
    char *json = NULL;
    /* Result of the send call. */
    esp_err_t err;

    if (root != NULL) {
        cJSON_AddBoolToObject(root, "ok", false);
        add_string(root, "error", message != NULL ? message : "request failed");
        json = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
    }
    json_headers(req, status);
    if (json == NULL) {
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"out of memory\"}");
    }
    err = httpd_resp_send(req, json, strlen(json));
    free(json);
    return err;
}

/** Sends one JSON document and frees it. NULL turns into a 500 error. */
esp_err_t pd_web_send_json_owned(httpd_req_t *req, const char *status, char *json)
{
    /* Result of the send call. */
    esp_err_t err;

    if (json == NULL) {
        return pd_web_send_error(req, "500 Internal Server Error", "out of memory");
    }
    json_headers(req, status);
    err = httpd_resp_send(req, json, strlen(json));
    free(json);
    return err;
}

/** Sends the small success document used by the command endpoint, or the pending document for status 202. */
static esp_err_t send_ok(httpd_req_t *req, unsigned status)
{
    json_headers(req, status == 202u ? "202 Accepted" : "200 OK");
    return httpd_resp_sendstr(req, status == 202u ? "{\"ok\":true,\"pending\":true}" : "{\"ok\":true}");
}

/** Returns the HTTP status line of a failed command status. Any status without a line here is a 400. */
static const char *failure_status_line(unsigned status)
{
    switch (status) {
    case 404u:
        return "404 Not Found";
    case 409u:
        return "409 Conflict";
    case 500u:
        return "500 Internal Server Error";
    case 503u:
        return "503 Service Unavailable";
    default:
        return "400 Bad Request";
    }
}

/** Asks the HTTP server to close the connection after the response. */
static void close_connection(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Connection", "close");
}

/**
 * Reads a request body into buf and terminates it.
 * The buffer must hold content_len plus one byte. Returns ESP_ERR_INVALID_SIZE when it does not.
 * Stops at the first receive timeout and after PD_WEB_BODY_MS in total, so a stalled client cannot hold the task.
 */
static esp_err_t read_body(httpd_req_t *req, char *buf, size_t cap, size_t *out_len)
{
    /* Bytes received so far. */
    size_t total = 0;
    /* Time when the read started, in microseconds. */
    int64_t start_us = esp_timer_get_time();

    if (req->content_len >= cap) {
        return ESP_ERR_INVALID_SIZE;
    }
    while (total < req->content_len) {
        /* Bytes received by one call. */
        int received = httpd_req_recv(req, buf + total, req->content_len - total);

        if (received == HTTPD_SOCK_ERR_TIMEOUT) {
            return ESP_ERR_TIMEOUT;
        }
        if (received <= 0) {
            return ESP_FAIL;
        }
        total += (size_t)received;
        /* The final piece is checked too, so a late body is rejected instead of saved after the page gave up. */
        if (esp_timer_get_time() - start_us > PD_WEB_BODY_MS * 1000LL) {
            return ESP_ERR_TIMEOUT;
        }
    }
    buf[total] = '\0';
    *out_len = total;
    return ESP_OK;
}

/**
 * Reads a request body of at most max bytes into a new buffer. Checks content_len first, then allocates
 * content_len plus one byte. Sends the existing too-large or unreadable error responses itself, so the
 * callers keep their own message texts. On success returns true with the terminated body in *body and its
 * length in *len; the caller frees the body. On failure sends the error response, stores its result in
 * *sent, and returns false.
 */
static bool read_body_alloc(httpd_req_t *req, size_t max, const char *too_large_text,
                            const char *unreadable_text, char **body, size_t *len, esp_err_t *sent)
{
    size_t length = 0; /* Received body length. */
    esp_err_t err;     /* Result of the read call. */

    if (req->content_len > max) {
        close_connection(req);
        *sent = pd_web_send_error(req, "400 Bad Request", too_large_text);
        return false;
    }
    *body = malloc((size_t)req->content_len + 1);
    if (*body == NULL) {
        *sent = pd_web_send_error(req, "500 Internal Server Error", "out of memory");
        return false;
    }
    err = read_body(req, *body, (size_t)req->content_len + 1, &length);
    if (err != ESP_OK) {
        free(*body);
        *body = NULL;
        close_connection(req);
        *sent = pd_web_send_error(req, "400 Bad Request", unreadable_text);
        return false;
    }
    *len = length;
    return true;
}

/* ------------------------------------------------------------------------------------------
 * State and log documents
 * ---------------------------------------------------------------------------------------- */

/** Builds the state document used by GET /api/state and the state WebSocket message. The caller frees it. */
char *pd_web_state_json(bool with_type)
{
    /* Extension state copied from the extension. Static: off the 6144-byte HTTP server task stack, the only caller task. */
    static pd_ext_state_capture_t capture;
    /* Network status copied from the network module. */
    pd_net_status_t net;
    /* Home Assistant status copied from the HA module. */
    pd_ha_status_t ha;
    /* Settings copied from the settings module. Static: off the 6144-byte HTTP server task stack, the only caller task. */
    static pd_settings_t settings;
    /* Current esp_timer time in microseconds. */
    int64_t now_us;
    /* Root of the state document. */
    cJSON *root;
    /* One nested object of the state document. */
    cJSON *node;
    /* Serialized state document. */
    char *json;

    pd_ext_state_capture(&capture);
    pd_net_status(&net);
    pd_ha_status(&ha);
    pd_settings_get(&settings);
    now_us = esp_timer_get_time();

    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    if (with_type) {
        cJSON_AddStringToObject(root, "type", "state");
    }
    cJSON_AddNumberToObject(root, "uptime_s", (double)(now_us / 1000000));

    if (!pd_ext_state_json(root, &settings, &net, &capture, now_us)) {
        cJSON_Delete(root);
        return NULL;
    }

    node = cJSON_AddObjectToObject(root, "wifi");
    if (node == NULL) {
        cJSON_Delete(root);
        return NULL;
    }
    cJSON_AddBoolToObject(node, "configured", net.sta_configured);
    cJSON_AddBoolToObject(node, "connected", net.sta_connected);
    add_string(node, "ssid", net.ssid);
    add_string(node, "ip", net.sta_ip);
    cJSON_AddNumberToObject(node, "rssi", (double)net.rssi);
    /* The page counts a join as new only when this link started after its save. */
    if (net.sta_connected) {
        cJSON_AddNumberToObject(node, "since_s", (double)net.sta_since_s);
    } else {
        cJSON_AddNullToObject(node, "since_s");
    }
    add_string(node, "error", net.sta_error);
    cJSON_AddBoolToObject(node, "ap_on", net.ap_on);
    add_string(node, "ap_ip", net.ap_ip);
    add_string(node, "ap_ssid", net.ap_ssid);

    node = cJSON_AddObjectToObject(root, "ha");
    if (node == NULL) {
        cJSON_Delete(root);
        return NULL;
    }
    cJSON_AddBoolToObject(node, "enabled", ha.enabled);
    cJSON_AddBoolToObject(node, "connected", ha.connected);
    add_string(node, "error", ha.error);
    add_string(node, "base", ha.base);

    cJSON_AddBoolToObject(root, "setup_done", settings.setup_done);
    cJSON_AddNumberToObject(root, "log_seq", (double)pd_log_seq());
    cJSON_AddNumberToObject(root, "cfg_seq", (double)pd_settings_version());

    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

/** Renders one log document from the caller's snapshot. */
static char *render_log(bool with_type, const pd_event_t *events, size_t count, uint32_t seq)
{
    /* Root of the log document. */
    cJSON *root = cJSON_CreateObject();
    /* Serialized log document. */
    char *json;

    if (root == NULL) {
        return NULL;
    }
    if ((!with_type || cJSON_AddStringToObject(root, "type", "log")) &&
        cJSON_AddNumberToObject(root, "seq", (double)seq) && add_events(root, events, count)) {
        json = cJSON_PrintUnformatted(root);
    } else {
        json = NULL;
    }
    cJSON_Delete(root);
    return json;
}

/**
 * Builds the log document for HTTP or WebSocket clients. On a join, render the pending delta
 * from the same event copy as the greeting so an append cannot split their common cursor.
 */
char *pd_web_log_json(bool with_type, bool full, uint32_t since_seq, uint32_t *seq_out, char **delta_out)
{
    /* Newest events copied from the log. */
    pd_event_t *events = malloc(sizeof(*events) * PD_WEB_LOG_MAX);
    /* Number of events copied. */
    size_t count;
    /* Newest sequence number in the same snapshot as the events. */
    uint32_t seq = 0;
    /* First event newer than the cursor, bounded by the retained history. */
    size_t start = 0;
    /* Serialized full or delta document. */
    char *json;

    if (delta_out != NULL) {
        *delta_out = NULL;
    }
    if (events == NULL) {
        return NULL;
    }
    count = pd_log_get(events, PD_WEB_LOG_MAX, &seq);
    if (seq_out != NULL) {
        *seq_out = seq;
    }
    if (seq > since_seq) {
        /* Number of events added since the previous document. */
        size_t n = seq - since_seq;

        if (n < count) {
            start = count - n;
        }
    } else if (!full) {
        free(events);
        return NULL;
    }
    json = full ? render_log(with_type, events, count, seq)
                : render_log(with_type, events + start, count - start, seq);
    if (delta_out != NULL && json != NULL && seq > since_seq) {
        *delta_out = render_log(with_type, events + start, count - start, seq);
        if (*delta_out == NULL) {
            /* Retry both documents together rather than advance just the new clients. */
            free(json);
            json = NULL;
        }
    }
    free(events);
    return json;
}

/* ------------------------------------------------------------------------------------------
 * WebSocket close
 * ---------------------------------------------------------------------------------------- */

/**
 * Closes one server socket and drops it from the tracked WebSocket list.
 * Runs in the HTTP server task in place of the default close handler.
 */
static void web_close_socket(httpd_handle_t hd, int fd)
{
    (void)hd;
    pd_web_ws_closed(fd); /* Also drops the socket from the chat-pending set. */
    close(fd); /* The descriptor may be invalid when the network stack closed it first. */
}

/* ------------------------------------------------------------------------------------------
 * OTA state
 * ---------------------------------------------------------------------------------------- */

/** Result of starting an upload. */
typedef enum {
    OTA_BEGIN_OK,      /**< The upload runs and the radio is held. */
    OTA_BEGIN_RUNNING, /**< Another upload runs. */
    OTA_BEGIN_RESTART, /**< A restart already owns the slot. */
    OTA_BEGIN_RADIO,   /**< A Wi-Fi join, scan, or settings apply runs; the upload can start once it ends. */
} ota_begin_t;

/**
 * Marks an OTA upload as running and holds every radio change of the network manager until the upload ends, so no
 * join, disconnect, channel change, or scan drops the transfer.
 */
static ota_begin_t ota_flag_begin(void)
{
    if (atomic_exchange(&s_ota_busy, true)) {
        return OTA_BEGIN_RUNNING;
    }
    if (!pd_restart_reserve()) {
        atomic_store(&s_ota_busy, false);
        return OTA_BEGIN_RESTART;
    }
    if (!pd_net_radio_hold(true)) {
        atomic_store(&s_ota_busy, false);
        pd_restart_cancel();
        return OTA_BEGIN_RADIO;
    }
    return OTA_BEGIN_OK;
}

/** Releases the radio before admitting another upload or restart after a failed upload. */
static void ota_flag_clear(void)
{
    pd_net_radio_hold(false);
    atomic_store(&s_ota_busy, false);
    pd_restart_cancel();
}

/**
 * Finds the other application slot, the next update target. Returns true with the partition in *inactive and its
 * description in *desc when that slot holds a readable app that is not the running one.
 */
static bool inactive_app(const esp_partition_t **inactive, esp_app_desc_t *desc)
{
    /* Running application partition. */
    const esp_partition_t *running = esp_ota_get_running_partition();

    *inactive = esp_ota_get_next_update_partition(NULL);
    return *inactive != NULL && (*inactive)->type == ESP_PARTITION_TYPE_APP &&
           (running == NULL || (*inactive)->address != running->address) &&
           esp_ota_get_partition_description(*inactive, desc) == ESP_OK;
}

/* ------------------------------------------------------------------------------------------
 * HTTP handlers
 * ---------------------------------------------------------------------------------------- */

/** Serves the gzip-compressed UI from flash in small chunks. Normal mode of both families; safe mode serves the recovery page. */
static esp_err_t handle_root(httpd_req_t *req)
{
    /* Total size of the embedded UI image. */
    size_t total = (size_t)(index_html_gz_end - index_html_gz_start);
    /* Bytes sent so far. */
    size_t offset = 0;
    /* Result of the current chunk send. */
    esp_err_t err;

    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    while (offset < total) {
        /* Bytes in this chunk. */
        size_t chunk = total - offset;

        if (chunk > PD_WEB_UI_CHUNK) {
            chunk = PD_WEB_UI_CHUNK;
        }
        err = httpd_resp_send_chunk(req, (const char *)(index_html_gz_start + offset), chunk);
        if (err != ESP_OK) {
            return err;
        }
        offset += chunk;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

#if defined(PD_HAS_PRINTER)
/** Serves GET /api/printers: the printers found by the last discovery scan. */
static esp_err_t handle_printers(httpd_req_t *req)
{
    /* Discovery results copied from the printer module. */
    pd_found_printer_t *printers;
    /* Number of results copied. */
    size_t count;
    /* True while a scan is running. */
    bool busy = false;
    /* Root of the response document. */
    cJSON *root;
    /* Printers array of the response document. */
    cJSON *array;
    /* Serialized response document. */
    char *json;
    /* Loop index over the results. */
    size_t i;

    printers = malloc(sizeof(*printers) * PD_WEB_PRINTER_MAX);
    if (printers == NULL) {
        return pd_web_send_error(req, "500 Internal Server Error", "out of memory");
    }
    count = pd_printer_scan_results(printers, PD_WEB_PRINTER_MAX, &busy);
    root = cJSON_CreateObject();
    if (root == NULL) {
        free(printers);
        return pd_web_send_error(req, "500 Internal Server Error", "out of memory");
    }
    cJSON_AddBoolToObject(root, "busy", busy);
    array = cJSON_AddArrayToObject(root, "printers");
    if (array != NULL) {
        for (i = 0; i < count; i++) {
            /* One printer record. */
            cJSON *item = cJSON_CreateObject();

            if (item == NULL) {
                break;
            }
            add_string(item, "serial", printers[i].serial);
            add_string(item, "ip", printers[i].ip);
            add_string(item, "model", printers[i].model);
            add_string(item, "name", printers[i].name);
            cJSON_AddItemToArray(array, item);
        }
    }
    free(printers);
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return pd_web_send_json_owned(req, "200 OK", json);
}
#endif

/** Serves GET /api/state. */
static esp_err_t handle_state(httpd_req_t *req)
{
    return pd_web_send_json_owned(req, "200 OK", pd_web_state_json(false));
}

/** Serves GET /api/info. */
static esp_err_t handle_info(httpd_req_t *req)
{
    /* Description of the running application. */
    const esp_app_desc_t *desc = esp_app_get_description();
    /* Running application partition. */
    const esp_partition_t *running = esp_ota_get_running_partition();
    /* Inactive application partition, the next update target. */
    const esp_partition_t *inactive;
    /* Description read from the inactive partition. */
    esp_app_desc_t inactive_desc;
    /* True when the inactive partition holds a readable app. */
    bool inactive_valid;
    /* Running project name, terminated. */
    char project[33] = "";
    /* Running build date and time, terminated. */
    char build[34] = "";
    /* Running ESP-IDF version, terminated. */
    char idf[33] = "";
    /* SHA-256 of the running app ELF as 64 hex digits, terminated. It changes with every code change, unlike build. */
    char elf_sha256[65] = "";
    /* Inactive project name, terminated. */
    char inactive_project[33] = "";
    /* Inactive version, terminated. */
    char inactive_version[33] = "";
    /* Root of the info document. */
    cJSON *root;
    /* Inactive partition object. */
    cJSON *node;
    /* Product features object. */
    cJSON *features;
    /* Serialized info document. */
    char *json;

    if (desc != NULL) {
        snprintf(project, sizeof(project), "%.32s", desc->project_name);
        snprintf(build, sizeof(build), "%.16s %.16s", desc->date, desc->time);
        snprintf(idf, sizeof(idf), "%.32s", desc->idf_ver);
        /* All 32 bytes; esp_app_get_elf_sha256() stops at CONFIG_APP_RETRIEVE_LEN_ELF_SHA, 9 digits by default. */
        for (size_t i = 0; i < sizeof(desc->app_elf_sha256); i++) {
            snprintf(elf_sha256 + 2 * i, 3, "%02x", desc->app_elf_sha256[i]);
        }
    }
    inactive_valid = inactive_app(&inactive, &inactive_desc);
    if (inactive_valid) {
        snprintf(inactive_project, sizeof(inactive_project), "%.32s",
                 inactive_desc.project_name);
        snprintf(inactive_version, sizeof(inactive_version), "%.32s", inactive_desc.version);
    }

    root = cJSON_CreateObject();
    if (root == NULL) {
        return pd_web_send_error(req, "500 Internal Server Error", "out of memory");
    }
    add_string(root, "product", pd_product()->name);
    add_string(root, "version", desc != NULL ? desc->version : "");
    add_string(root, "project", project);
    add_string(root, "build", build);
    add_string(root, "idf", idf);
    add_string(root, "elf_sha256", elf_sha256);
    add_string(root, "mac", pd_net_mac_id());
#ifdef CONFIG_IDF_TARGET
    add_string(root, "chip", CONFIG_IDF_TARGET);
#else
    add_string(root, "chip", "esp32c3");
#endif
    add_string(root, "running", running != NULL ? running->label : "");
    cJSON_AddBoolToObject(root, "safe_mode", pd_bootguard_safe_mode());
    if (inactive_valid) {
        node = cJSON_AddObjectToObject(root, "inactive");
        if (node != NULL) {
            add_string(node, "label", inactive->label);
            add_string(node, "project", inactive_project);
            add_string(node, "version", inactive_version);
            cJSON_AddBoolToObject(node, "valid", true);
            cJSON_AddBoolToObject(node, "is_stock",
                                  pd_ota_is_stock(inactive_project, pd_product()->stock_project,
                                                  pd_product()->stock_project_alt));
        }
    } else {
        cJSON_AddNullToObject(root, "inactive");
    }
    /* Web server health: tracked WebSocket clients, failed sends, and the longest queued work item. */
    node = cJSON_AddObjectToObject(root, "web");
    if (node != NULL) {
        /* This handler runs in the HTTP server task, the only task that reads the push counters. */
        size_t ws_clients = 0;    /* Tracked WebSocket clients. */
        uint32_t ws_send_fails = 0; /* Failed WebSocket sends since boot. */
        uint32_t work_max_ms = 0;   /* Longest push pass in milliseconds since boot. */

        pd_web_ws_stats(&ws_clients, &ws_send_fails, &work_max_ms);
        cJSON_AddNumberToObject(node, "ws_clients", (double)ws_clients);
        cJSON_AddNumberToObject(node, "ws_send_fails", ws_send_fails);
        cJSON_AddNumberToObject(node, "work_max_ms", work_max_ms);
    }
    /* Heap health: a falling minimum or largest block shows a leak or fragmentation before Wi-Fi buffers fail. */
    node = cJSON_AddObjectToObject(root, "heap");
    if (node != NULL) {
        cJSON_AddNumberToObject(node, "free", (double)heap_caps_get_free_size(MALLOC_CAP_8BIT));
        cJSON_AddNumberToObject(node, "min", (double)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT));
        cJSON_AddNumberToObject(node, "largest", (double)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    }
    features = cJSON_AddObjectToObject(root, "features");
    if (features != NULL) {
#ifdef PD_HAS_DIAG
        cJSON_AddBoolToObject(features, "diagnostics", true);
#else
        cJSON_AddBoolToObject(features, "diagnostics", false);
#endif
    }
    pd_ext_info_json(root, features);
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return pd_web_send_json_owned(req, "200 OK", json);
}

/** Serves GET /api/settings. */
static esp_err_t handle_settings_get(httpd_req_t *req)
{
    /* Query string length, zero when absent. */
    size_t query_len = httpd_req_get_url_query_len(req);
    /* Copy of the query string. */
    char *query = NULL;
    /* Value of the credentials key. */
    char credentials[8] = "";
    /* True when the caller asked for the secret fields. */
    bool include = false;
    /* Settings document returned by the settings module. */
    char *json;

    if (query_len > 0) {
        query = malloc(query_len + 1);
        if (query != NULL) {
            if (httpd_req_get_url_query_str(req, query, query_len + 1) == ESP_OK &&
                httpd_query_key_value(query, "credentials", credentials,
                                      sizeof(credentials)) == ESP_OK &&
                strcmp(credentials, "1") == 0) {
                include = true;
            }
            free(query);
        }
    }
    json = pd_settings_to_json(include);
    return pd_web_send_json_owned(req, "200 OK", json);
}

/** Serves POST /api/settings. */
static esp_err_t handle_settings_post(httpd_req_t *req)
{
    /* Request body buffer. */
    char *body;
    /* Received body length. */
    size_t length = 0;
    /* Settings change mask. */
    uint32_t changed = 0;
    /* Reason for a rejected document. */
    char message[96] = "";
    /* Result of the read and apply calls. */
    esp_err_t err;
    /* Root of the success document. */
    cJSON *root;
    /* Serialized success document. */
    char *json;

    if (!read_body_alloc(req, PD_WEB_BODY_MAX, "settings document is larger than 4 KiB",
                         "cannot read the settings document", &body, &length, &err)) {
        return err;
    }
    err = pd_settings_apply_json(body, length, true, &changed, message, sizeof(message));
    free(body);
#ifdef PD_FAMILY_POWER
    if (err == ESP_ERR_NOT_ALLOWED) {
        /* The power owner gate refused an output setting during an update: a conflict, not bad input. */
        return pd_web_send_error(req, "409 Conflict", message[0] != '\0' ? message : "settings rejected");
    }
#endif
    if (err != ESP_OK) {
        /* A rejected request is a 400. No memory or a flash error is a 500. */
        const char *status = (err == ESP_ERR_INVALID_ARG || err == ESP_ERR_INVALID_SIZE ||
                              err == ESP_ERR_INVALID_STATE)
                                 ? "400 Bad Request"
                                 : "500 Internal Server Error";
        return pd_web_send_error(req, status, message[0] != '\0' ? message : "settings rejected");
    }

    root = cJSON_CreateObject();
    if (root == NULL) {
        return pd_web_send_error(req, "500 Internal Server Error", "out of memory");
    }
    log_changed_groups(changed);
    cJSON_AddBoolToObject(root, "ok", true);
    add_changed_groups(root, changed);
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return pd_web_send_json_owned(req, "200 OK", json);
}

/**
 * Reads and parses a command request body. On success returns true with the document in *root and the command
 * name in *name, valid until *root is deleted. On failure sends the error response, stores its result in *sent,
 * and returns false.
 */
static bool command_read(httpd_req_t *req, cJSON **root, const char **name, esp_err_t *sent)
{
    /* Request body buffer. */
    char *body;
    /* Received body length. */
    size_t length = 0;
    /* The cmd member of the document. */
    cJSON *cmd;

    if (!read_body_alloc(req, PD_WEB_CMD_MAX, "command is larger than 1 KiB", "cannot read the command",
                         &body, &length, sent)) {
        return false;
    }
    *root = cJSON_ParseWithLength(body, length);
    free(body);
    if (*root == NULL) {
        *sent = pd_web_send_error(req, "400 Bad Request", "invalid JSON");
        return false;
    }
    cmd = cJSON_GetObjectItemCaseSensitive(*root, "cmd");
    if (!cJSON_IsString(cmd) || cmd->valuestring == NULL) {
        cJSON_Delete(*root);
        *sent = pd_web_send_error(req, "400 Bad Request", "missing cmd field");
        return false;
    }
    *name = cmd->valuestring;
    return true;
}

/**
 * Sets the other application slot as the next boot slot. Returns false with a reason in message when the
 * slot holds no valid app or the boot data cannot be written.
 */
static bool command_boot_inactive(char *message, size_t message_size)
{
    /* Inactive application partition, the next update target. */
    const esp_partition_t *inactive;
    /* Description read from the inactive partition. */
    esp_app_desc_t desc;
    /* Result of the boot slot call. */
    esp_err_t err;

    if (!inactive_app(&inactive, &desc)) {
        snprintf(message, message_size, "the inactive slot is not a valid app");
        return false;
    }
    err = esp_ota_set_boot_partition(inactive);
    if (err != ESP_OK) {
        snprintf(message, message_size, "cannot set the boot slot: %s", esp_err_to_name(err));
        return false;
    }
    pd_log_event(PD_LOG_INFO, "Boot slot set to %s", inactive->label);
    return true;
}

/**
 * Ends a command request: frees the parsed document, sends the error or the success document with the status of
 * the result, and schedules the restart after a successful response.
 */
static esp_err_t command_finish(httpd_req_t *req, cJSON *root, const pd_ext_command_result_t *result,
                                bool restart)
{
    /* Result of the send call. */
    esp_err_t err;

    cJSON_Delete(root);
    if (!result->ok) {
        return pd_web_send_error(req, failure_status_line(result->status),
                                 result->error[0] != '\0' ? result->error : "command failed");
    }
    err = send_ok(req, result->status);
    if (restart) {
        pd_restart_later(PD_WEB_RESTART_MS);
    }
    return err;
}

/**
 * Runs the shared network and printer commands in normal mode. Returns true for a recognized command.
 */
static bool command_shared(const char *name, bool *ok, char *message, size_t message_size)
{
    /* Result of the called function. */
    esp_err_t err;

    if (strcmp(name, "wifi_scan") == 0) {
        err = pd_net_scan_start();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            *ok = false;
            snprintf(message, message_size, "cannot start the Wi-Fi scan: %s", esp_err_to_name(err));
        }
    } else if (strcmp(name, "wifi_retry") == 0) {
        if (pd_net_retry() != ESP_OK) {
            *ok = false;
            snprintf(message, message_size, "no Wi-Fi network is saved");
        }
    }
#if defined(PD_HAS_PRINTER)
    else if (strcmp(name, "printer_scan") == 0) {
        err = pd_printer_scan_start();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            *ok = false;
            snprintf(message, message_size, "cannot start the printer scan: %s", esp_err_to_name(err));
        }
    } else if (strcmp(name, "refresh") == 0) {
        err = pd_printer_request_full();
        if (err != ESP_OK) {
            /* Seconds until a full report is allowed again. */
            uint32_t wait_s = pd_printer_full_wait_s();

            *ok = false;
            if (wait_s > 0) {
                snprintf(message, message_size, "full report not due for %u s", (unsigned)wait_s);
            } else {
                snprintf(message, message_size, "cannot request a full report: %s", esp_err_to_name(err));
            }
        }
    }
#endif
    else {
        return false;
    }
    return true;
}

/** Serves POST /api/command. Safe mode answers every command except restart and boot_inactive with a refusal. */
static esp_err_t handle_command(httpd_req_t *req)
{
    /* Parsed command document. */
    cJSON *root;
    /* Command name, valid until the document is deleted. */
    const char *name;
    /* Outcome of the command: success until a branch fails it. */
    pd_ext_command_result_t result = {.ok = true, .status = 200u, .error = ""};
    bool safe = pd_bootguard_safe_mode(); /**< Recovery mode accepts only restart and boot_inactive. */
    bool boot;    /**< The command selects the other slot. */
    bool reset;   /**< The command erases the settings record. */
    bool restart; /**< The command requires a delayed restart on success. */
    /* Result of the called function. */
    esp_err_t err;

    if (!command_read(req, &root, &name, &err)) {
        return err;
    }
    pd_activity();

    boot = strcmp(name, "boot_inactive") == 0;
    reset = !safe && strcmp(name, "factory_reset") == 0;
    restart = boot || reset || strcmp(name, "restart") == 0;
    if (safe && !restart) {
        result.ok = false;
        snprintf(result.error, sizeof(result.error), "not available in safe mode");
    } else if (restart && !pd_restart_reserve()) {
        result.ok = false;
        result.status = 409u;
        snprintf(result.error, sizeof(result.error), "Update or restart in progress. Try again later");
    } else if (restart) {
        /* Keep the reservation through the response and timer delay unless preparation fails. */
        if (reset) {
            err = pd_settings_factory_reset();
            if (err != ESP_OK) {
                result.ok = false;
#ifdef PD_FAMILY_POWER
                if (err == ESP_ERR_NOT_ALLOWED) {
                    result.status = 409u; /* The owner gate refused output settings during an update. */
                }
#endif
                snprintf(result.error, sizeof(result.error), "cannot erase the settings: %s", esp_err_to_name(err));
            } else {
                pd_log_event(PD_LOG_INFO, "Factory reset requested");
            }
        } else if (!safe && pd_settings_ready() && (err = pd_settings_flush()) != ESP_OK) {
            result.ok = false;
            result.status = 500u;
            snprintf(result.error, sizeof(result.error), "Settings not saved (%s). Try again", esp_err_to_name(err));
        } else if (boot) {
            result.ok = command_boot_inactive(result.error, sizeof(result.error));
        }
        if (!result.ok) {
            pd_restart_cancel();
        }
    } else if (command_shared(name, &result.ok, result.error, sizeof(result.error))) {
        /* Handled by the shared commands. */
    } else if (pd_ext_command(name, root, &result)) {
        /* Handled by the extension commands. */
    } else if (strcmp(name, "log_clear") == 0) {
        pd_log_clear();
        pd_web_ws_log_cleared();
    } else {
        result.ok = false;
        result.status = PD_WEB_UNKNOWN_COMMAND_STATUS;
        snprintf(result.error, sizeof(result.error), "unknown command");
    }
    /* A failure of a shared command carries no status of its own: it is a 400. */
    if (!result.ok && result.status < 400u) {
        result.status = 400u;
    }
    return command_finish(req, root, &result, restart);
}

/** Serves GET /api/wifi/scan. */
static esp_err_t handle_wifi_scan(httpd_req_t *req)
{
    /* Scan results copied from the network module. */
    pd_wifi_ap_t *networks;
    /* Number of results copied. */
    size_t count;
    /* True while a scan is running. */
    bool busy = false;
    /* Root of the response document. */
    cJSON *root;
    /* Networks array of the response document. */
    cJSON *array;
    /* Serialized response document. */
    char *json;
    /* Loop index over the results. */
    size_t i;

    networks = malloc(sizeof(*networks) * PD_WEB_SCAN_MAX);
    if (networks == NULL) {
        return pd_web_send_error(req, "500 Internal Server Error", "out of memory");
    }
    count = pd_net_scan_results(networks, PD_WEB_SCAN_MAX, &busy);
    root = cJSON_CreateObject();
    if (root == NULL) {
        free(networks);
        return pd_web_send_error(req, "500 Internal Server Error", "out of memory");
    }
    cJSON_AddBoolToObject(root, "busy", busy);
    array = cJSON_AddArrayToObject(root, "networks");
    if (array != NULL) {
        for (i = 0; i < count; i++) {
            /* One network record. */
            cJSON *item = cJSON_CreateObject();

            if (item == NULL) {
                break;
            }
            add_string(item, "ssid", networks[i].ssid);
            cJSON_AddNumberToObject(item, "rssi", (double)networks[i].rssi);
            cJSON_AddBoolToObject(item, "secure", networks[i].secure);
            cJSON_AddItemToArray(array, item);
        }
    }
    free(networks);
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return pd_web_send_json_owned(req, "200 OK", json);
}

/** Serves GET /api/log. */
static esp_err_t handle_log(httpd_req_t *req)
{
    return pd_web_send_json_owned(req, "200 OK", pd_web_log_json(false, true, 0, NULL, NULL));
}

/** Sends a 302 redirect to the given location. */
static esp_err_t redirect_to(httpd_req_t *req, const char *location)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", location);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, NULL, 0);
}

/** Handles the known captive-portal probe paths. */
static esp_err_t handle_portal(httpd_req_t *req)
{
    /* Network status, used for the hotspot address. */
    pd_net_status_t net;
    /* Redirect target. */
    char location[64];

    pd_net_status(&net);
    if (net.ap_on) {
        /* Hotspot address, falling back to the default. */
        const char *ip = (net.ap_ip[0] != '\0') ? net.ap_ip : PD_AP_IP_DEFAULT;

        snprintf(location, sizeof(location), "http://%s/", ip);
    } else {
        snprintf(location, sizeof(location), "/");
    }
    return redirect_to(req, location);
}

/** Answers unknown /api paths with a JSON 404. */
static esp_err_t handle_api_not_found(httpd_req_t *req)
{
    if (req->content_len > 0) {
        close_connection(req);
    }
    return pd_web_send_error(req, "404 Not Found", "unknown API path");
}

/** Answers unknown non-API GET paths, with a captive redirect while the hotspot runs. */
static esp_err_t handle_not_found(httpd_req_t *req)
{
    /* Network status, used for the hotspot state. */
    pd_net_status_t net;

    pd_net_status(&net);
    if (net.ap_on) {
        return redirect_to(req, "/");
    }
    return httpd_resp_send_404(req);
}

/** Start of the recovery page, up to the page title text. */
static const char s_page_head1[] =
    "<!doctype html><html><head><meta charset=utf-8>"
    "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
    "<title>";

/** End of the page head after the title text: the style sheet and the body start. */
static const char s_page_head2[] =
    "</title>"
    "<style>body{font:16px system-ui,sans-serif;max-width:30em;margin:1em auto;padding:0 1em}"
    "button,input{font:inherit;margin:.3em 0}button{padding:.5em 1em}progress{width:100%}"
    "dt{font-weight:600}dd{margin:0 0 .5em}</style></head><body>";

/** Format of the introduction of the recovery page: fills in the device noun of the product descriptor. */
#define PD_WEB_INTRO_FMT "<h1>Recovery mode</h1><p>The %s started in safe mode. Upload a firmware file to repair it.</p>"

/** Upload form and restart buttons of the recovery page. */
static const char s_page_actions[] =
    "<h2>Upload firmware</h2>"
    "<input type=file id=f accept=.bin> <button id=u>Upload</button>"
    "<progress id=p value=0 max=100 hidden></progress>"
    "<h2>Other actions</h2>"
    "<button id=r>Restart</button> <button id=b>Boot other slot</button>";

/** Status line and script tag that follow the action buttons. */
static const char s_page_script_open[] = "<p id=m role=status></p><script>";

/** Script of the recovery page up to the device noun of the upload success message. */
static const char s_page_script_a[] =
    "var $=function(i){return document.getElementById(i)},m=$('m');"
    "function say(t){m.textContent=t}"
    "function cmd(c){var x=new XMLHttpRequest();x.open('POST','/api/command');"
    "x.onload=function(){var j={};try{j=JSON.parse(x.responseText)}catch(e){}"
    "say(x.status==200?'Restarting. Reload this page in a few seconds.':j.error||'Command failed. Try again.')};"
    "x.onerror=function(){say('No response from the device. Check the connection and try again.')};x.send(JSON.stringify({cmd:c}))}"
    "$('r').onclick=function(){cmd('restart')};"
    "$('b').onclick=function(){cmd('boot_inactive')};"
    "$('u').onclick=function(){var f=$('f').files[0];if(!f){say('Choose a file first.');return}"
    "var x=new XMLHttpRequest(),p=$('p');x.open('POST','/ota');x.setRequestHeader('OTA-Type','ota_fw');"
    "p.hidden=false;x.upload.onprogress=function(e){if(e.lengthComputable)p.value=100*e.loaded/e.total};"
    "x.onload=function(){say(x.status==200?'Update written. The ";

/** Script of the recovery page after the device noun of the upload success message. */
static const char s_page_script_b[] =
    " restarts into the new firmware.':"
    "'Update failed: '+x.responseText)};x.onerror=function(){say('Upload failed. Check the connection and try again.')};"
    "say('Uploading\u2026');x.send(f)}";

/** End of the recovery page. */
static const char s_page_end[] = "</script></body></html>";

/** Sends a page as the given text pieces, in order. The list ends with NULL. */
static esp_err_t send_page(httpd_req_t *req, const char *const *parts)
{
    /* Result of the current send call. */
    esp_err_t err = ESP_OK;

    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    for (; err == ESP_OK && *parts != NULL; parts++) {
        err = httpd_resp_send_chunk(req, *parts, HTTPD_RESP_USE_STRLEN);
    }
    if (err != ESP_OK) {
        return err;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

/** Serves GET / in safe mode: the recovery page with the product, version, running slot, and reason. */
static esp_err_t handle_safe_root(httpd_req_t *req)
{
    /* Description of the running application. */
    const esp_app_desc_t *desc = esp_app_get_description();
    /* Running application partition. */
    const esp_partition_t *running = esp_ota_get_running_partition();
    /* Status list built from the running values. */
    char status[320];
    /* Heading and introduction of the recovery page, with the device noun of the product. */
    char intro[160];
    /* Page pieces in send order. */
    const char *const parts[] = {s_page_head1, "Recovery mode", s_page_head2, intro, status,
                                 s_page_actions, s_page_script_open, s_page_script_a, pd_product()->noun,
                                 s_page_script_b, s_page_end, NULL};

    snprintf(intro, sizeof(intro), PD_WEB_INTRO_FMT, pd_product()->noun);

    snprintf(status, sizeof(status),
             "<dl><dt>Product</dt><dd>%.32s</dd><dt>Version</dt><dd>%.32s</dd>"
             "<dt>Running slot</dt><dd>%.16s</dd><dt>Reason</dt><dd>%.96s</dd></dl>",
             pd_product()->name, desc != NULL ? desc->version : "", running != NULL ? running->label : "",
             pd_bootguard_safe_reason());
    return send_page(req, parts);
}

#ifdef PD_HAS_DIAG
/** Serves GET /api/diagnostics: the read-only device report. */
static esp_err_t handle_diagnostics(httpd_req_t *req)
{
    return pd_web_send_json_owned(req, "200 OK", pd_diag_json());
}
#endif

#ifdef PD_HAS_DIAG
/** Serves GET /api/diagnostics/flash?region=...: raw bytes of the bootloader, partition table, or otadata region. */
static esp_err_t handle_diagnostics_flash(httpd_req_t *req)
{
    /* Query string. A longer query is truncated and rejected; "region=partition_table" fits. */
    char query[40] = "";
    /* Value of the region key. */
    char region[24] = "";
    /* Flash offset of the region. */
    uint32_t offset = 0;
    /* Size of the region in bytes. */
    uint32_t size = 0;
    /* Read buffer. */
    uint8_t *buffer;
    /* Bytes sent so far. */
    uint32_t done = 0;
    /* Result of the read and send calls. */
    esp_err_t err = ESP_OK;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "region", region, sizeof(region)) != ESP_OK ||
        !pd_diag_region(region, &offset, &size)) {
        return pd_web_send_error(req, "400 Bad Request", "region must be bootloader, partition_table, or otadata");
    }
    buffer = malloc(PD_WEB_DIAG_CHUNK);
    if (buffer == NULL) {
        return pd_web_send_error(req, "500 Internal Server Error", "out of memory");
    }
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    while (done < size && err == ESP_OK) {
        /* Bytes in this chunk. */
        uint32_t chunk = size - done < PD_WEB_DIAG_CHUNK ? size - done : PD_WEB_DIAG_CHUNK;

        err = esp_flash_read(NULL, buffer, offset + done, chunk);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "flash read at 0x%x failed: %s", (unsigned)(offset + done), esp_err_to_name(err));
            break;
        }
        err = httpd_resp_send_chunk(req, (const char *)buffer, (ssize_t)chunk);
        done += chunk;
    }
    free(buffer);
    if (err != ESP_OK) {
        /* A partial body cannot be told from a complete one, so a failure drops the connection. */
        return err;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}
#endif

/**
 * Returns the chip that an uploaded image must target. Every family checks the chip id of its own build target and the
 * running chip revision, so an image of another chip is refused before it is written.
 */
static pd_ota_chip_t ota_required_chip(void)
{
    /* Running chip description. */
    esp_chip_info_t info;

    esp_chip_info(&info);
    return (pd_ota_chip_t){.chip_id = (uint16_t)CONFIG_IDF_FIRMWARE_CHIP_ID, .revision = info.revision};
}

/** Serves POST /ota with the stock app-only upload contract. */
static esp_err_t handle_ota(httpd_req_t *req)
{
    /* Value of the OTA-Type header. */
    char ota_type[16];
    /* Length of the OTA-Type header value. */
    size_t type_len;
    /* Inactive application slot that receives the image. */
    const esp_partition_t *update;
    /* OTA session handle. */
    esp_ota_handle_t ota = 0;
    /* True while the OTA APIs own the handle. */
    bool handle_open = false;
    /* Receive buffer. */
    uint8_t *buffer;
    /* Bytes written to the slot. */
    size_t written = 0;
    /* First bytes of the image, held until the project name can be checked. */
    uint8_t head[PD_OTA_HEAD_LEN];
    /* Chip that the image header must name. */
    pd_ota_chip_t ota_chip = ota_required_chip();
    /* Bytes stored in head. */
    size_t head_len = 0;
    /* Consecutive receive timeouts. */
    int timeouts = 0;
    /* Result of the current step. */
    esp_err_t err;
    /* Status line of a failure response. */
    const char *status = "500 Internal Server Error";
    /* Error text of a failure response; holds the project refusal with a 32-byte image project name. */
    char message[128] = "";
    /* Success response body. */
    char response[48];

    type_len = httpd_req_get_hdr_value_len(req, "OTA-Type");
    if (type_len == 0 || type_len >= sizeof(ota_type) ||
        httpd_req_get_hdr_value_str(req, "OTA-Type", ota_type, sizeof(ota_type)) != ESP_OK ||
        strcmp(ota_type, "ota_fw") != 0) {
        close_connection(req);
        return pd_web_send_error(req, "400 Bad Request", "missing or wrong OTA-Type header");
    }

    update = esp_ota_get_next_update_partition(NULL);
    if (update == NULL) {
        close_connection(req);
        return pd_web_send_error(req, "500 Internal Server Error", "no inactive application slot");
    }
    if (req->content_len > update->size) {
        close_connection(req);
        return pd_web_send_error(req, "400 Bad Request", "image is larger than the inactive slot");
    }
    switch (ota_flag_begin()) {
    case OTA_BEGIN_RUNNING:
        close_connection(req);
        return pd_web_send_error(req, "400 Bad Request", "an update is already running");
    case OTA_BEGIN_RESTART:
        close_connection(req);
        return pd_web_send_error(req, "409 Conflict", "Restart in progress. Try again after restart");
    case OTA_BEGIN_RADIO:
        close_connection(req);
        return pd_web_send_error(req, "503 Service Unavailable", "Wi-Fi is changing. Try again in a few seconds");
    case OTA_BEGIN_OK:
    default:
        break;
    }

    pd_ext_ota(true);
    buffer = malloc(PD_WEB_OTA_BUF);
    if (buffer == NULL) {
        pd_ext_ota(false);
        ota_flag_clear();
        close_connection(req);
        return pd_web_send_error(req, "500 Internal Server Error", "out of memory");
    }

    err = ESP_OK;

    while (err == ESP_OK) {
        /* Bytes received by one call. */
        int received = httpd_req_recv(req, (char *)buffer, PD_WEB_OTA_BUF);

        if (received == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts >= PD_WEB_RECV_RETRIES) {
                err = ESP_ERR_TIMEOUT;
                status = "400 Bad Request";
                snprintf(message, sizeof(message), "upload timed out");
            }
            continue;
        }
        if (received < 0) {
            err = ESP_FAIL;
            status = "400 Bad Request";
            snprintf(message, sizeof(message), "upload was interrupted");
            break;
        }
        if (received == 0) {
            break;
        }
        timeouts = 0;
        /* Start of the bytes in buffer that are not yet written to the slot. */
        size_t offset = 0;

        if (!handle_open) {
            /* Bytes of this chunk that go into head. */
            size_t n = (size_t)received < PD_OTA_HEAD_LEN - head_len ? (size_t)received
                                                                     : PD_OTA_HEAD_LEN - head_len;

            memcpy(head + head_len, buffer, n);
            head_len += n;
            offset = n;
            if (head_len < PD_OTA_HEAD_LEN) {
                continue;
            }
            if (!pd_ota_check_head_ex(head, head_len, esp_app_get_description()->project_name,
                                      pd_product()->stock_project, pd_product()->stock_project_alt, &ota_chip,
                                      message, sizeof(message))) {
                err = ESP_ERR_INVALID_ARG;
                status = "400 Bad Request";
                break;
            }
            err = esp_ota_begin(update, OTA_WITH_SEQUENTIAL_WRITES, &ota);
            if (err != ESP_OK) {
                status = "500 Internal Server Error";
                snprintf(message, sizeof(message), "cannot start the update: %s",
                         esp_err_to_name(err));
                break;
            }
            handle_open = true;
            err = esp_ota_write(ota, head, head_len);
            if (err != ESP_OK) {
                status = "500 Internal Server Error";
                snprintf(message, sizeof(message), "cannot write the image: %s",
                         esp_err_to_name(err));
                break;
            }
            written = head_len;
        }
        if ((size_t)received == offset) {
            continue;
        }
        if (written + ((size_t)received - offset) > update->size) {
            err = ESP_ERR_INVALID_SIZE;
            status = "400 Bad Request";
            snprintf(message, sizeof(message), "image is larger than the inactive slot");
            break;
        }
        err = esp_ota_write(ota, buffer + offset, (size_t)received - offset);
        if (err != ESP_OK) {
            status = "500 Internal Server Error";
            snprintf(message, sizeof(message), "cannot write the image: %s",
                     esp_err_to_name(err));
            break;
        }
        written += (size_t)received - offset;
    }

    if (err == ESP_OK && !handle_open) {
        err = ESP_ERR_INVALID_SIZE;
        status = "400 Bad Request";
        snprintf(message, sizeof(message), "upload ended before the full image arrived");
    }
    if (err == ESP_OK && req->content_len > 0 && written < req->content_len) {
        err = ESP_ERR_INVALID_SIZE;
        status = "400 Bad Request";
        snprintf(message, sizeof(message), "upload ended before the full image arrived");
    }
    if (err == ESP_OK) {
        err = esp_ota_end(ota);
        handle_open = false;
        if (err != ESP_OK) {
            status = "400 Bad Request";
            snprintf(message, sizeof(message), "image check failed: %s",
                     esp_err_to_name(err));
        }
    }
    if (err == ESP_OK) {
        err = esp_ota_set_boot_partition(update);
        if (err != ESP_OK) {
            status = "500 Internal Server Error";
            snprintf(message, sizeof(message), "cannot select the new slot: %s",
                     esp_err_to_name(err));
        }
    }

    if (err != ESP_OK) {
        if (handle_open) {
            /* Result of the abort call. esp_ota_end already releases the handle. */
            esp_err_t abort_err = esp_ota_abort(ota);

            if (abort_err != ESP_OK) {
                ESP_LOGW(TAG, "OTA abort failed: %s", esp_err_to_name(abort_err));
            }
        }
        free(buffer);
        pd_ext_ota(false);
        ota_flag_clear();
        pd_log_event(PD_LOG_ERROR, "Firmware update failed: %s",
                     message[0] != '\0' ? message : "unknown error");
        close_connection(req);
        return pd_web_send_error(req, status, message[0] != '\0' ? message : "firmware update failed");
    }

    free(buffer);
    pd_log_event(PD_LOG_INFO, "Firmware update written to %s", update->label);
    snprintf(response, sizeof(response), "{\"ok\":true,\"restart_ms\":%u}",
             (unsigned)PD_WEB_RESTART_MS);
    json_headers(req, "200 OK");
    err = httpd_resp_sendstr(req, response);
    pd_restart_later(PD_WEB_RESTART_MS);
    return err;
}

/**
 * Captive-portal probe paths. Both servers register them, so a phone that joins the hotspot always lands on the page.
 */
static const httpd_uri_t s_portal_routes[] = {
    {.uri = "/generate_204", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/gen_204", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/connecttest.txt", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/ncsi.txt", .method = HTTP_GET, .handler = handle_portal},
};

/**
 * Every HTTP route of the server. The order matters because the first match wins. The diagnostics routes sit before
 * the API catch-all route and exist only in a PD_DIAG build.
 */
static const httpd_uri_t s_routes[] = {
    {.uri = "/", .method = HTTP_GET, .handler = handle_root},
#ifdef PD_FAMILY_HEATER
    {.uri = "/ws", .method = HTTP_GET, .handler = pd_web_ws_handler, .is_websocket = true,
     .supported_subprotocol = "chat", .ws_post_handshake_cb = pd_web_ws_post_handshake},
#else
    {.uri = "/ws", .method = HTTP_GET, .handler = pd_web_ws_handler, .is_websocket = true},
#endif
    {.uri = "/ota", .method = HTTP_POST, .handler = handle_ota},
    {.uri = "/api/state", .method = HTTP_GET, .handler = handle_state},
    {.uri = "/api/info", .method = HTTP_GET, .handler = handle_info},
    {.uri = "/api/settings", .method = HTTP_GET, .handler = handle_settings_get},
    {.uri = "/api/settings", .method = HTTP_POST, .handler = handle_settings_post},
    {.uri = "/api/command", .method = HTTP_POST, .handler = handle_command},
    {.uri = "/api/wifi/scan", .method = HTTP_GET, .handler = handle_wifi_scan},
#if defined(PD_HAS_PRINTER)
    {.uri = "/api/printers", .method = HTTP_GET, .handler = handle_printers},
#endif
    {.uri = "/api/log", .method = HTTP_GET, .handler = handle_log},
#ifdef PD_HAS_DIAG
    {.uri = "/api/diagnostics", .method = HTTP_GET, .handler = handle_diagnostics},
    {.uri = "/api/diagnostics/flash", .method = HTTP_GET, .handler = handle_diagnostics_flash},
#endif
};

/**
 * Every fallback route. They register last, so the extension routes and the specific core routes always win.
 * The API catch-all answers JSON 404. Other GET requests redirect to the root while the hotspot runs.
 */
static const httpd_uri_t s_tail_routes[] = {
    {.uri = "/api/*", .method = HTTP_ANY, .handler = handle_api_not_found},
    {.uri = "/*", .method = HTTP_GET, .handler = handle_not_found},
};

/** Every HTTP route of the safe-mode server. It shares the OTA, info, command, and redirect handlers. */
static const httpd_uri_t s_safe_routes[] = {
    {.uri = "/", .method = HTTP_GET, .handler = handle_safe_root},
    {.uri = "/ota", .method = HTTP_POST, .handler = handle_ota},
    {.uri = "/api/info", .method = HTTP_GET, .handler = handle_info},
    {.uri = "/api/command", .method = HTTP_POST, .handler = handle_command},
};

/* ------------------------------------------------------------------------------------------
 * Liveness check
 * ---------------------------------------------------------------------------------------- */

/** Returns the low 32 bits of the uptime in milliseconds. Differences stay correct across the wrap. */
static uint32_t uptime_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/** Work item that runs in the HTTP server task and records that the task is alive. */
static void live_work_fn(void *arg)
{
    (void)arg;
    s_live_ran_ms = uptime_ms();
    s_live_seen = true;
}

/** Sample the clock after the heartbeat. A newer heartbeat would otherwise look almost 2^32 ms old. */
static uint32_t live_age_ms(void)
{
    uint32_t last = atomic_load(&s_live_ran_ms); /**< Last probe completion, possibly during the queue call. */
    return uptime_ms() - last;
}

bool pd_web_alive(void)
{
    return atomic_load(&s_live_seen) && live_age_ms() <= 20000u;
}

/**
 * Liveness tick. Queues one no-op work item for the HTTP server task, then restarts the chip when no item
 * ran for 60 s and no OTA upload runs. A hang restart is recorded for the boot guard first. In safe mode
 * the tick also restarts the chip 10 minutes after start when no OTA upload runs. That restart is a normal one.
 */
static void live_tick(void *arg)
{
    /* Current uptime in milliseconds. */
    uint32_t now_ms = uptime_ms();
    /* Result of the queue call. */
    esp_err_t err;

    (void)arg;
    if (atomic_load(&s_ota_busy)) {
        /* An upload keeps the HTTP server task busy, so the work item cannot run. Count the task as alive. */
        s_live_ran_ms = now_ms;
        return;
    }
    if (s_live_safe && (uint32_t)(now_ms - s_live_start_ms) >= PD_WEB_SAFE_LIMIT_MS && pd_restart_reserve()) {
        ESP_LOGW(TAG, "safe mode ended after 10 minutes without an upload, restarting");
        pd_log_event(PD_LOG_WARN, "Safe mode ended after 10 minutes. Restarting");
        esp_restart();
        return;
    }
    /* A failed queue call leaves the last run time old, so it counts as not run. */
    err = httpd_queue_work(s_server, live_work_fn, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "liveness work was not queued: %s", esp_err_to_name(err));
    }
    /* Queueing can run a probe or start an upload. Exclude only uploads: a stuck restart request
     * can hold the ordinary restart slot indefinitely without ever arming its timer. */
    if (live_age_ms() > PD_WEB_LIVE_LIMIT_MS && !atomic_exchange(&s_ota_busy, true)) {
        ESP_LOGE(TAG, "web server task did not run for %u s, restarting", (unsigned)(PD_WEB_LIVE_LIMIT_MS / 1000));
        pd_log_event(PD_LOG_ERROR, "Web server hang detected. Restarting");
        pd_bootguard_mark_hang();
        esp_restart();
    }
}

/** Starts the periodic liveness check for the running HTTP server. A failure is logged and not fatal. */
static void live_start(bool safe)
{
    /* Periodic timer description. */
    esp_timer_create_args_t args = {
        .callback = live_tick,
        .name = "ps_web_live",
    };
    /* Result of the timer calls. */
    esp_err_t err;

    if (s_live_timer != NULL) {
        return;
    }
    s_live_start_ms = uptime_ms();
    s_live_ran_ms = s_live_start_ms;
    s_live_safe = safe;
    err = esp_timer_create(&args, &s_live_timer);
    if (err == ESP_OK) {
        err = esp_timer_start_periodic(s_live_timer, (uint64_t)PD_WEB_LIVE_PERIOD_MS * 1000ULL);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "liveness check did not start: %s", esp_err_to_name(err));
        if (s_live_timer != NULL) {
            esp_timer_delete(s_live_timer);
            s_live_timer = NULL;
        }
    }
}

/* ------------------------------------------------------------------------------------------
 * Route registration and start
 * ---------------------------------------------------------------------------------------- */

/**
 * Registers one route table on the running server. Adds the number of registered routes to *registered.
 */
static esp_err_t register_routes(const httpd_uri_t *routes, size_t count, size_t *registered)
{
    size_t i;      /* Loop index over the route table. */
    esp_err_t err; /* Result of one registration. */

    for (i = 0; i < count; i++) {
        err = httpd_register_uri_handler(s_server, &routes[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "cannot register %s: %s", routes[i].uri, esp_err_to_name(err));
            return err;
        }
        (*registered)++;
    }
    return ESP_OK;
}

/**
 * Starts the HTTP server on port 80. The core routes register first, then the extension routes, then the portal
 * routes, and then the fallback routes, so a specific route always wins over the API fallback. Stores the number
 * of registered routes in *registered. Leaves s_server NULL on failure.
 */
static esp_err_t start_server(const httpd_uri_t *routes, size_t count, const httpd_uri_t *ext, size_t ext_count,
                              const httpd_uri_t *portal, size_t portal_count, const httpd_uri_t *tail,
                              size_t tail_count, size_t *registered)
{
    /* HTTP server configuration. */
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    /* Result of the start and registration calls. */
    esp_err_t err;

    config.server_port = 80;
    config.stack_size = 6144;
    config.max_open_sockets = PD_WEB_HTTPD_SOCKETS;
    config.max_uri_handlers = (uint16_t)(count + ext_count + portal_count + tail_count);
    config.lru_purge_enable = true;
    /* TCP keep-alive closes a socket whose peer vanished (for example a phone that left Wi-Fi) in about 20 s. */
    config.keep_alive_enable = true;
    config.keep_alive_idle = 5;
    config.keep_alive_interval = 5;
    config.keep_alive_count = 3;
    config.send_wait_timeout = PD_WEB_SEND_TIMEOUT_S;
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.close_fn = web_close_socket; /* Drop a closed WebSocket fd before its number is reused. */

    err = httpd_start(&s_server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "cannot start the web server: %s", esp_err_to_name(err));
        s_server = NULL;
        return err;
    }
    *registered = 0;
    err = register_routes(routes, count, registered);
    if (err == ESP_OK && ext != NULL && ext_count != 0) {
        err = register_routes(ext, ext_count, registered);
    }
    if (err == ESP_OK && portal != NULL && portal_count != 0) {
        err = register_routes(portal, portal_count, registered);
    }
    if (err == ESP_OK && tail != NULL && tail_count != 0) {
        err = register_routes(tail, tail_count, registered);
    }
    if (err != ESP_OK) {
        httpd_stop(s_server);
        s_server = NULL;
    }
    return err;
}

/** Starts the HTTP server, the WebSocket push timer, and the liveness check. */
esp_err_t pd_web_start(void)
{
    /* Result of the start calls. */
    esp_err_t err;
    /* Number of registered routes. */
    size_t registered;

    if (s_server != NULL) {
        return ESP_OK;
    }
    const httpd_uri_t *ext; /* Extension routes of this family. */
    size_t ext_count = 0;   /* Number of extension routes. */

    ext = pd_ext_web_routes(&ext_count);
    err = start_server(s_routes, sizeof(s_routes) / sizeof(s_routes[0]), ext, ext_count, s_portal_routes,
                       sizeof(s_portal_routes) / sizeof(s_portal_routes[0]), s_tail_routes,
                       sizeof(s_tail_routes) / sizeof(s_tail_routes[0]), &registered);
    if (err != ESP_OK) {
        return err;
    }
    if (pd_web_push_start(s_server) != ESP_OK) {
        ESP_LOGE(TAG, "cannot start the WebSocket push task");
        pd_web_push_disable();
        httpd_stop(s_server);
        s_server = NULL;
        return ESP_ERR_NO_MEM;
    }
    live_start(false);
    ESP_LOGI(TAG, "web server listening on port 80 with %u routes", (unsigned)registered);
    return ESP_OK;
}

/** Starts the safe-mode HTTP server and the liveness check. It starts no push timer. */
esp_err_t pd_web_start_safe(void)
{
    /* Result of the start call. */
    esp_err_t err;
    /* Number of registered routes. */
    size_t registered;

    if (s_server != NULL) {
        return ESP_OK;
    }
    err = start_server(s_safe_routes, sizeof(s_safe_routes) / sizeof(s_safe_routes[0]), NULL, 0,
                       s_portal_routes, sizeof(s_portal_routes) / sizeof(s_portal_routes[0]), s_tail_routes,
                       sizeof(s_tail_routes) / sizeof(s_tail_routes[0]), &registered);
    if (err != ESP_OK) {
        return err;
    }
    live_start(true);
    ESP_LOGW(TAG, "safe-mode web server listening on port 80 with %u routes", (unsigned)registered);
    return ESP_OK;
}

/** Pauses pushes during an upload or a forced hang restart. */
bool pd_web_ota_flag(void)
{
    return atomic_load(&s_ota_busy);
}
