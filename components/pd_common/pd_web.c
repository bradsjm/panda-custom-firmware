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
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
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

/** Number of client sockets the HTTP server holds at once. The power and heater products need fewer than a light bar. */
#if defined(PD_FAMILY_POWER) || defined(PD_FAMILY_HEATER)
#define PD_WEB_HTTPD_SOCKETS 3
/** Number of WebSocket clients the server tracks. One socket stays free for HTTP requests. */
#define PD_WEB_WS_MAX 2
#else
#define PD_WEB_HTTPD_SOCKETS 7
/** Number of WebSocket clients the server tracks. One socket stays free for HTTP requests. */
#define PD_WEB_WS_MAX 3
#endif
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
/** Period of the WebSocket push timer in milliseconds. */
#define PD_WEB_PUSH_PERIOD_MS 250
/** Minimum time between two state messages in microseconds. */
#define PD_WEB_STATE_GAP_US 250000
/** Interval of the unconditional state refresh in microseconds. */
#define PD_WEB_STATE_REFRESH_US 5000000

/** Period of the liveness check in milliseconds. */
#define PD_WEB_LIVE_PERIOD_MS 10000
/** Longest time the HTTP server task may run no queued work before the check restarts the chip, in milliseconds. */
#define PD_WEB_LIVE_LIMIT_MS 60000
/** Time after which safe mode restarts into normal mode when no OTA upload runs, in milliseconds. */
#define PD_WEB_SAFE_LIMIT_MS 600000

/** Running HTTP server handle, NULL before pd_web_start(). */
static httpd_handle_t s_server;
/** Lock for the client list. NULL before pd_web_start(). */
static SemaphoreHandle_t s_lock;
/** Tracked client socket numbers, oldest first. */
static int s_ws_fds[PD_WEB_WS_MAX];
/** Number of valid entries in s_ws_fds. */
static size_t s_ws_count;
/** Legacy format flag of each tracked client, parallel to s_ws_fds. */
static bool s_ws_legacy[PD_WEB_WS_MAX];
#ifdef PD_FAMILY_HEATER
/** Sockets whose handshake asked for the chat subprotocol, -1 for a free slot. Guarded by s_lock. */
static int s_ws_chat_pending[PD_WEB_HTTPD_SOCKETS];
/** Time of the last legacy settings push, in microseconds. */
static int64_t s_legacy_push_us;
#endif
/** True while an OTA upload runs or a successful upload waits for the restart. Atomic: the push timer reads it without a lock. */
static atomic_bool s_ota_active;
/** WebSocket sends that failed since boot. Used only in the HTTP server task. */
static uint32_t s_ws_send_fails;
/** Longest push pass in milliseconds since boot. Used only in the HTTP server task. */
static uint32_t s_work_max_ms;
/** Sequence number of the last log document sent by the push work. Used only in the HTTP server task after start. */
static uint32_t s_last_log_seq;
/** esp_timer time of the last regular state send. Used only in the HTTP server task after start. */
static int64_t s_push_last_state_us;
/** esp_timer time of the last periodic state send, or of the last idle pass. Used only in the HTTP server task after start. */
static int64_t s_push_last_periodic_us;
/** State version at the last state send or idle pass. Used only in the HTTP server task after start. */
static uint32_t s_push_version;
/** Periodic push timer, NULL until the push starts. */
static esp_timer_handle_t s_push_timer;
/** True while the push timer may queue work. Atomic: the timer callback reads it without a lock. */
static atomic_bool s_push_enabled;
/** True from the moment the timer reserves one push work item until that item ends. Guarded by s_push_mux. */
static bool s_push_pending;
/** Critical section of s_push_pending. Held for a flag access only. */
static portMUX_TYPE s_push_mux = portMUX_INITIALIZER_UNLOCKED;
/** Millisecond time (low 32 bits) when the liveness work item last ran in the HTTP server task. */
static volatile uint32_t s_live_ran_ms;
/** True after the first liveness work item ran in the HTTP server task. */
static volatile bool s_live_seen;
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

/** Adds the "events" array of the event log to a JSON object. */
static void add_events(cJSON *root, const pd_event_t *events, size_t count)
{
    /* Array that receives the event records. */
    cJSON *array = cJSON_AddArrayToObject(root, "events");
    /* Loop index over the event records. */
    size_t i;

    if (array == NULL) {
        return;
    }
    for (i = 0; i < count; i++) {
        /* One event record. */
        cJSON *item = cJSON_CreateObject();

        if (item == NULL) {
            return;
        }
        cJSON_AddNumberToObject(item, "t", (double)events[i].uptime_s);
        cJSON_AddStringToObject(item, "level", log_level_name(events[i].level));
        add_string(item, "msg", events[i].msg);
        cJSON_AddItemToArray(array, item);
    }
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
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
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
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    err = httpd_resp_send(req, json, strlen(json));
    free(json);
    return err;
}

/** Sends the small success document used by the command endpoint, or the pending document for status 202. */
static esp_err_t send_ok(httpd_req_t *req, unsigned status)
{
    httpd_resp_set_status(req, status == 202u ? "202 Accepted" : "200 OK");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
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

/* ------------------------------------------------------------------------------------------
 * State and log documents
 * ---------------------------------------------------------------------------------------- */

/** Builds the state document used by GET /api/state and the state WebSocket message. */
static char *build_state_json(bool with_type)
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

    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

/**
 * Builds the log document used by GET /api/log and the log WebSocket message.
 * A full document holds the newest events.
 * A delta document holds only the events after since_seq. seq is the newest
 * sequence number used for the count, so the caller can keep its own cursor.
 */
static char *build_log_json(bool with_type, bool full, uint32_t since_seq, uint32_t *seq_out)
{
    /* Newest events copied from the log. */
    pd_event_t *events;
    /* Number of events copied. */
    size_t count;
    /* Newest sequence number in the same snapshot as the events. */
    uint32_t seq = 0;
    /* First event copied into the document. */
    size_t start = 0;
    /* Root of the log document. */
    cJSON *root;
    /* Serialized log document. */
    char *json;

    events = malloc(sizeof(*events) * PD_WEB_LOG_MAX);
    if (events == NULL) {
        return NULL;
    }
    count = pd_log_get(events, PD_WEB_LOG_MAX, &seq);
    if (seq_out != NULL) {
        *seq_out = seq;
    }
    if (!full) {
        if (seq <= since_seq) {
            free(events);
            return NULL;
        }
        /* Number of events newer than the last sent document. */
        size_t new_count = seq - since_seq;

        if (new_count < count) {
            start = count - new_count;
        }
    }
    root = cJSON_CreateObject();
    if (root == NULL) {
        free(events);
        return NULL;
    }
    if (with_type) {
        cJSON_AddStringToObject(root, "type", "log");
    }
    cJSON_AddNumberToObject(root, "seq", (double)seq);
    add_events(root, events + start, count - start);
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    free(events);
    return json;
}

/* ------------------------------------------------------------------------------------------
 * WebSocket client tracking and work items
 * ---------------------------------------------------------------------------------------- */

/** Sends one text WebSocket frame. Returns false on a socket error. */
static bool ws_send_text(httpd_handle_t server, int fd, const char *json)
{
    /* Frame description passed to the server. */
    httpd_ws_frame_t frame = {0};

    frame.type = HTTPD_WS_TYPE_TEXT;
    frame.payload = (uint8_t *)json;
    frame.len = strlen(json);
    frame.final = true;
    return httpd_ws_send_frame_async(server, fd, &frame) == ESP_OK;
}

#ifdef PD_FAMILY_HEATER
/** Removes one socket from the chat-pending set. Guarded by s_lock. Defined after the client list helper. */
static void ws_chat_pending_remove_locked(int fd);
#endif

/** Removes one socket number from the tracked client list. */
static void ws_remove_client(int fd)
{
    /* Loop index over the tracked clients. */
    size_t i;

    if (s_lock == NULL || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    for (i = 0; i < s_ws_count; i++) {
        if (s_ws_fds[i] == fd) {
            memmove(&s_ws_fds[i], &s_ws_fds[i + 1],
                    sizeof(s_ws_fds[0]) * (s_ws_count - i - 1));
            memmove(&s_ws_legacy[i], &s_ws_legacy[i + 1],
                    sizeof(s_ws_legacy[0]) * (s_ws_count - i - 1));
            s_ws_count--;
            break;
        }
    }
#ifdef PD_FAMILY_HEATER
    ws_chat_pending_remove_locked(fd);
#endif
    xSemaphoreGive(s_lock);
}

#ifdef PD_FAMILY_HEATER
/** Removes one socket from the chat-pending set. Guarded by s_lock. */
static void ws_chat_pending_remove_locked(int fd)
{
    for (size_t i = 0; i < PD_WEB_HTTPD_SOCKETS; i++) {
        if (s_ws_chat_pending[i] == fd) {
            s_ws_chat_pending[i] = -1;
        }
    }
}

/** Takes one socket out of the chat-pending set. Returns true when the handshake asked for chat. Lock held. */
static bool ws_chat_pending_take_locked(int fd)
{
    for (size_t i = 0; i < PD_WEB_HTTPD_SOCKETS; i++) {
        if (s_ws_chat_pending[i] == fd) {
            s_ws_chat_pending[i] = -1;
            return true;
        }
    }
    return false;
}

/** Returns true when the handshake of fd asked for the chat subprotocol. Takes the lock itself. */
static bool ws_chat_pending_has(int fd)
{
    /* True when fd waits in the pending set. */
    bool found = false;
    /* Pending slot index. */
    size_t i;

    if (s_lock == NULL || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    for (i = 0; i < PD_WEB_HTTPD_SOCKETS; i++) {
        if (s_ws_chat_pending[i] == fd) {
            found = true;
            break;
        }
    }
    xSemaphoreGive(s_lock);
    return found;
}

/** Trims spaces and tabs around one protocol token in place. */
static void ws_trim_token(char **token)
{
    char *end; /* End of the trimmed token. */

    while (**token == ' ' || **token == '\t') {
        (*token)++;
    }
    end = *token + strlen(*token);
    while (end > *token && (end[-1] == ' ' || end[-1] == '\t')) {
        end--;
    }
    *end = '\0';
}

/**
 * Classifies a WebSocket handshake. A client that names the chat subprotocol is recorded as pending, so the next
 * client scan marks its socket as a stock legacy client. Runs in the HTTP server task. Returns ESP_OK in every case.
 */
static esp_err_t ws_post_handshake(httpd_req_t *req)
{
    char proto[128];      /* Sec-WebSocket-Protocol value. */
    size_t proto_len;     /* Header length. */
    char *token;          /* Current protocol token. */
    char *comma;          /* Next comma. */
    int fd;               /* Socket of the handshake. */

    if (req == NULL) {
        return ESP_OK;
    }
    proto_len = httpd_req_get_hdr_value_len(req, "Sec-WebSocket-Protocol");
    if (proto_len == 0 || proto_len >= sizeof(proto) ||
        httpd_req_get_hdr_value_str(req, "Sec-WebSocket-Protocol", proto, sizeof(proto)) != ESP_OK) {
        return ESP_OK;
    }
    token = proto;
    while (token != NULL) {
        comma = strchr(token, ',');
        if (comma != NULL) {
            *comma = '\0';
        }
        ws_trim_token(&token);
        if (strcmp(token, "chat") == 0) {
            fd = httpd_req_to_sockfd(req);
            if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
                size_t i = 0;       /* Pending slot index. */
                int free_slot = -1; /* First free pending slot, -1 when none. */

                for (i = 0; i < PD_WEB_HTTPD_SOCKETS; i++) {
                    if (s_ws_chat_pending[i] == fd) {
                        break; /* Already recorded: one entry tracks each socket. */
                    }
                    if (free_slot < 0 && s_ws_chat_pending[i] == -1) {
                        free_slot = (int)i;
                    }
                }
                if (i == PD_WEB_HTTPD_SOCKETS && free_slot >= 0) {
                    s_ws_chat_pending[free_slot] = fd;
                }
                xSemaphoreGive(s_lock);
            }
            break;
        }
        token = comma != NULL ? comma + 1 : NULL;
    }
    return ESP_OK;
}
#endif

/**
 * Closes one server socket and drops it from the tracked WebSocket list.
 * Runs in the HTTP server task in place of the default close handler.
 */
static void web_close_socket(httpd_handle_t hd, int fd)
{
    (void)hd;
    ws_remove_client(fd); /* Also drops the socket from the chat-pending set. */
    close(fd); /* The descriptor may be invalid when the network stack closed it first. */
}

/** Returns true while at least one WebSocket client is tracked. */
static bool ws_has_clients(void)
{
    /* True when the list is not empty. */
    bool any = false;

    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        any = s_ws_count > 0;
        xSemaphoreGive(s_lock);
    }
    return any;
}

/** Returns true while at least one tracked client uses the native format. */
static bool ws_has_native(void)
{
    /* True when a native client is tracked. */
    bool any = false;
    /* Client index. */
    size_t i;

    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        for (i = 0; i < s_ws_count; i++) {
            if (!s_ws_legacy[i]) {
                any = true;
                break;
            }
        }
        xSemaphoreGive(s_lock);
    }
    return any;
}

static void ws_drop_failed(int fd);

#ifdef PD_FAMILY_HEATER
/**
 * Marks one client as using the legacy format. Only the heater family serves the stock legacy protocol.
 * A client that the scan does not track yet goes into the chat-pending set, so the next scan marks it as legacy.
 */
static void ws_set_legacy(int fd)
{
    size_t i; /**< Client index. */
    int free_slot = -1; /**< First free chat-pending slot, -1 when none. */

    if (s_lock == NULL || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    for (i = 0; i < s_ws_count; i++) {
        if (s_ws_fds[i] == fd) {
            s_ws_legacy[i] = true;
            xSemaphoreGive(s_lock);
            return;
        }
    }
    for (i = 0; i < PD_WEB_HTTPD_SOCKETS; i++) {
        if (s_ws_chat_pending[i] == fd) {
            break;
        }
        if (free_slot < 0 && s_ws_chat_pending[i] == -1) {
            free_slot = (int)i;
        }
    }
    if (i == PD_WEB_HTTPD_SOCKETS && free_slot >= 0) {
        s_ws_chat_pending[free_slot] = fd;
    }
    xSemaphoreGive(s_lock);
}
#endif

/** Returns true when fd uses the legacy format. */
static bool ws_is_legacy(int fd)
{
    size_t i; /* Client index. */
    bool legacy = false; /* Result. */

    if (s_lock == NULL || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    for (i = 0; i < s_ws_count; i++) {
        if (s_ws_fds[i] == fd) {
            legacy = s_ws_legacy[i];
            break;
        }
    }
    xSemaphoreGive(s_lock);
    return legacy;
}

#ifdef PD_FAMILY_HEATER
/** Sends one reply to a legacy socket, if it still is one. */
static bool ws_send_legacy(httpd_handle_t server, int fd, const char *json)
{
    if (json == NULL) {
        return true;
    }
    if (httpd_ws_get_fd_info(server, fd) != HTTPD_WS_CLIENT_WEBSOCKET) {
        ws_remove_client(fd);
        return false;
    }
    if (!ws_send_text(server, fd, json)) {
        ws_drop_failed(fd);
        return false;
    }
    return true;
}

/** Sends the current legacy settings snapshot to every legacy socket. */
static void ws_push_legacy(httpd_handle_t server)
{
    int fds[PD_WEB_WS_MAX]; /* Legacy client copy. */
    size_t count = 0;       /* Number of legacy clients. */
    size_t i;               /* Client index. */
    char *json;             /* Settings snapshot. */

    if (s_lock == NULL || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    for (i = 0; i < s_ws_count; i++) {
        if (s_ws_legacy[i]) {
            fds[count++] = s_ws_fds[i];
        }
    }
    xSemaphoreGive(s_lock);
    if (count == 0) {
        return;
    }
    json = pd_ext_legacy_ws_push();
    for (i = 0; i < count; i++) {
        (void)ws_send_legacy(server, fds[i], json);
    }
    cJSON_free(json);
}
#endif

/** Returns true when fd is present in a client list. */
static bool fd_in_list(const int *list, size_t count, int fd)
{
    /* Loop index over the list. */
    size_t i;

    for (i = 0; i < count; i++) {
        if (list[i] == fd) {
            return true;
        }
    }
    return false;
}

/**
 * Drops a WebSocket client whose send failed and shuts its socket down at once. Without this, the
 * next scan would find the same stalled socket again and block the server on it once more.
 * shutdown() needs no server work-queue slot and keeps the session slot; the server sees the dead
 * socket and runs its normal cleanup through web_close_socket(). A later send on it fails at once.
 */
static void ws_drop_failed(int fd)
{
    s_ws_send_fails++;
    ws_remove_client(fd);
    shutdown(fd, SHUT_RDWR);
}

/** Sends one document to every tracked client and drops clients with send errors. */
static void ws_broadcast(const char *json)
{
    /* Copy of the client list used without the lock. */
    int fds[PD_WEB_WS_MAX];
    /* Number of clients in the copy. */
    size_t count = 0;
    /* Loop index over the copy. */
    size_t i;

    if (s_lock == NULL || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    count = s_ws_count;
    memcpy(fds, s_ws_fds, sizeof(fds[0]) * count);
    xSemaphoreGive(s_lock);

    for (i = 0; i < count; i++) {
        if (ws_is_legacy(fds[i])) {
            continue;
        }
        /* A tracked fd may have closed and been reused by a plain HTTP client since the scan. */
        if (httpd_ws_get_fd_info(s_server, fds[i]) != HTTPD_WS_CLIENT_WEBSOCKET) {
            ws_remove_client(fds[i]);
            continue;
        }
        if (!ws_send_text(s_server, fds[i], json)) {
            ws_drop_failed(fds[i]);
        }
    }
}

/**
 * Reconciles the tracked clients with the sockets the server reports as WebSocket.
 * Sends the first state and the full log to a newly connected client.
 */
static void ws_scan_clients(httpd_handle_t server)
{
    /* Socket numbers of every client the server holds. */
    int clients[PD_WEB_HTTPD_SOCKETS];
    /* Entry count of clients: the array size on input, the filled entries on output. */
    size_t client_count = PD_WEB_HTTPD_SOCKETS;
    /* Socket numbers of the clients that use the WebSocket protocol. */
    int present[PD_WEB_HTTPD_SOCKETS];
    /* Number of entries in present. */
    size_t present_count = 0;
    /* Client list after the scan. */
    int next[PD_WEB_WS_MAX];
    /* Number of entries in next. */
    size_t next_count = 0;
    /* Legacy flags of the clients in next. */
    bool next_legacy[PD_WEB_WS_MAX] = {false};
    /* Clients that appeared in this scan. */
    int fresh[PD_WEB_WS_MAX];
    /* Number of entries in fresh. */
    size_t fresh_count = 0;
    /* Client sockets closed for overflow in this scan. */
    int victims[PD_WEB_HTTPD_SOCKETS];
    /* Number of entries in victims. */
    size_t victim_count = 0;
    /* Socket number. */
    int fd;
    /* Loop index over the old client list. */
    size_t i;
    /* Result of the client list call. */
    esp_err_t list_err;
    /* State document for new clients. */
    char *state_json = NULL;
    /* Log document for new clients. */
    char *log_json = NULL;
    /* True when a new native client waits for the first state and log. */
    bool need_native = false;

    /* Ask the server for its own client sockets; lwIP descriptors start above any fixed bound. */
    list_err = httpd_get_client_list(server, &client_count, clients);
    if (list_err != ESP_OK) {
        ESP_LOGW(TAG, "short client list: %s", esp_err_to_name(list_err));
    }
    for (i = 0; i < client_count; i++) {
        if (httpd_ws_get_fd_info(server, clients[i]) == HTTPD_WS_CLIENT_WEBSOCKET) {
            present[present_count++] = clients[i];
        }
    }

    if (s_lock == NULL || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    /* Keep the old clients that are still connected. */
    for (i = 0; i < s_ws_count; i++) {
        /* Socket number of one old client. */
        int old_fd = s_ws_fds[i];

        if (fd_in_list(present, present_count, old_fd)) {
            bool was_legacy = s_ws_legacy[i]; /* Format of this old client. */

            next[next_count] = old_fd;
            next_legacy[next_count] = was_legacy;
            next_count++;
        }
    }
    /* Add the clients that connected since the previous scan. */
    for (i = 0; i < present_count; i++) {
        fd = present[i];
        if (fd_in_list(next, next_count, fd)) {
            continue;
        }
        if (next_count == PD_WEB_WS_MAX) {
            /* Close the oldest client to make room for the new one. */
            int victim = next[0];

            victims[victim_count++] = victim;
            memmove(&next[0], &next[1], sizeof(next[0]) * (PD_WEB_WS_MAX - 1));
            memmove(&next_legacy[0], &next_legacy[1], sizeof(next_legacy[0]) * (PD_WEB_WS_MAX - 1));
            next_count--;
        }
        next_legacy[next_count] = false;
#ifdef PD_FAMILY_HEATER
        next_legacy[next_count] = ws_chat_pending_take_locked(fd);
#endif
        next[next_count++] = fd;
    }
    /* Record which clients are new. */
    for (i = 0; i < present_count && fresh_count < PD_WEB_WS_MAX; i++) {
        fd = present[i];
        if (fd_in_list(next, next_count, fd) && !fd_in_list(s_ws_fds, s_ws_count, fd)) {
            fresh[fresh_count++] = fd;
        }
    }
    memcpy(s_ws_fds, next, sizeof(next[0]) * next_count);
    memcpy(s_ws_legacy, next_legacy, sizeof(next_legacy[0]) * next_count);
    s_ws_count = next_count;
    xSemaphoreGive(s_lock);

    for (i = 0; i < victim_count; i++) {
        /* Result of the close request. */
        esp_err_t err = httpd_sess_trigger_close(server, victims[i]);

        if (err != ESP_OK) {
            ESP_LOGW(TAG, "cannot close old WebSocket client %d: %s", victims[i],
                     esp_err_to_name(err));
        }
    }

    if (fresh_count == 0) {
        return;
    }
    pd_activity();
    for (i = 0; i < fresh_count; i++) {
        if (!ws_is_legacy(fresh[i])) {
            need_native = true; /* A new native client waits for the state and the log. */
            break;
        }
    }
    if (need_native) {
        state_json = build_state_json(true);
        log_json = build_log_json(true, true, 0, NULL);
        if (state_json == NULL) {
            ESP_LOGW(TAG, "cannot build the first state message");
        }
        if (log_json == NULL) {
            ESP_LOGW(TAG, "cannot build the first log message");
        }
    }
    for (i = 0; i < fresh_count; i++) {
        /* The fd may have closed and been reused by a plain HTTP client since the scan. */
        if (httpd_ws_get_fd_info(server, fresh[i]) != HTTPD_WS_CLIENT_WEBSOCKET) {
            ws_remove_client(fresh[i]);
            continue;
        }
#ifdef PD_FAMILY_HEATER
        if (ws_is_legacy(fresh[i])) {
            char *hello = pd_ext_legacy_ws_hello(); /* Legacy settings snapshot. */

            if (hello != NULL) {
                (void)ws_send_legacy(server, fresh[i], hello);
                cJSON_free(hello);
            }
            continue;
        }
#endif
        if (state_json != NULL && !ws_send_text(server, fresh[i], state_json)) {
            ws_drop_failed(fresh[i]);
            continue;
        }
        if (log_json != NULL && !ws_send_text(server, fresh[i], log_json)) {
            ws_drop_failed(fresh[i]);
        }
    }
    free(state_json);
    free(log_json);
}

/* ------------------------------------------------------------------------------------------
 * OTA state
 * ---------------------------------------------------------------------------------------- */

/** Result of starting an upload. */
typedef enum {
    OTA_BEGIN_OK,      /**< The upload runs and the radio is held. */
    OTA_BEGIN_RUNNING, /**< Another upload runs. */
    OTA_BEGIN_RADIO,   /**< A Wi-Fi join, scan, or settings apply runs; the upload can start once it ends. */
} ota_begin_t;

/**
 * Marks an OTA upload as running and holds every radio change of the network manager until the upload ends, so no
 * join, disconnect, channel change, or scan drops the transfer.
 */
static ota_begin_t ota_flag_begin(void)
{
    /* True when this caller started the upload. */
    bool started = false;

    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        if (!atomic_load(&s_ota_active)) {
            atomic_store(&s_ota_active, true);
            started = true;
        }
        xSemaphoreGive(s_lock);
    }
    if (!started) {
        return OTA_BEGIN_RUNNING;
    }
    if (!pd_net_radio_hold(true)) { /* Outside s_lock: the hold waits for a running manager pass. */
        if (xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
            atomic_store(&s_ota_active, false);
            xSemaphoreGive(s_lock);
        }
        return OTA_BEGIN_RADIO;
    }
    return OTA_BEGIN_OK;
}

/** Clears the OTA flag after a failed upload and releases the radio hold, so held network work runs. */
static void ota_flag_clear(void)
{
    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        atomic_store(&s_ota_active, false);
        xSemaphoreGive(s_lock);
    }
    pd_net_radio_hold(false);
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

#if defined(PD_FAMILY_LIGHT) || defined(PD_FAMILY_HEATER)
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

/**
 * Handles a frame sent by a WebSocket client.
 * The protocol is server to client only. Connection tracking happens in ws_scan_clients().
 */
static esp_err_t handle_ws_frame(httpd_req_t *req)
{
    /* Frame header read from the client. */
    httpd_ws_frame_t frame = {0};
    /* Payload buffer for a short client frame. */
    uint8_t *payload = NULL;
    /* Result of the receive calls. */
    esp_err_t err;

    err = httpd_ws_recv_frame(req, &frame, 0);
    if (err != ESP_OK || frame.len == 0) {
        return ESP_OK;
    }
    if (frame.len > 1024) {
        return ESP_ERR_INVALID_SIZE;
    }
    payload = malloc(frame.len);
    if (payload == NULL) {
        return ESP_ERR_NO_MEM;
    }
    frame.payload = payload;
    err = httpd_ws_recv_frame(req, &frame, frame.len);
    if (err == ESP_OK && frame.len > 0 && frame.type == HTTPD_WS_TYPE_TEXT) {
        int fd = httpd_req_to_sockfd(req); /* Socket of this frame. */
        bool selected = false;              /* True when this frame selects the legacy format. */
        char *reply = NULL;                 /* Legacy reply, when any. */
#ifdef PD_FAMILY_HEATER
        if (ws_is_legacy(fd)) {
            reply = pd_ext_legacy_ws_request((const char *)frame.payload, frame.len, &selected);
            if (reply == NULL) {
                reply = pd_ext_legacy_ws_hello();
            }
        } else {
            bool chat = ws_chat_pending_has(fd); /* The handshake asked for chat: a stock client. */

            reply = pd_ext_legacy_ws_request((const char *)frame.payload, frame.len, &selected);
            if (chat || selected) {
                ws_set_legacy(fd); /* Before the answer, so the scan tracks the socket as legacy. */
            }
            if (chat && reply == NULL) {
                reply = pd_ext_legacy_ws_hello();
            }
        }
        if (reply != NULL) {
            (void)ws_send_legacy(s_server, fd, reply);
            cJSON_free(reply);
        }
#else
        (void)fd;
        (void)selected;
        (void)reply;
#endif
    }
    free(payload);
    return (err == ESP_OK) ? ESP_OK : ESP_FAIL;
}

/** Serves GET /api/state. */
static esp_err_t handle_state(httpd_req_t *req)
{
    return pd_web_send_json_owned(req, "200 OK", build_state_json(false));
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
    /* Running version, terminated. */
    char version[33] = "";
    /* Running build date and time, terminated. */
    char build[34] = "";
    /* Running ESP-IDF version, terminated. */
    char idf[33] = "";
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
        snprintf(version, sizeof(version), "%.32s", desc->version);
        snprintf(build, sizeof(build), "%.16s %.16s", desc->date, desc->time);
        snprintf(idf, sizeof(idf), "%.32s", desc->idf_ver);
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
        /* This handler runs in the HTTP server task, the only task that changes the client list. */
        cJSON_AddNumberToObject(node, "ws_clients", (double)s_ws_count);
        cJSON_AddNumberToObject(node, "ws_send_fails", s_ws_send_fails);
        cJSON_AddNumberToObject(node, "work_max_ms", s_work_max_ms);
    }
    features = cJSON_AddObjectToObject(root, "features");
    if (features != NULL) {
        cJSON_AddBoolToObject(features, "diagnostics", pd_product()->diagnostics);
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

    if (req->content_len > PD_WEB_BODY_MAX) {
        close_connection(req);
        return pd_web_send_error(req, "400 Bad Request", "settings document is larger than 4 KiB");
    }
    body = malloc(PD_WEB_BODY_MAX + 1);
    if (body == NULL) {
        return pd_web_send_error(req, "500 Internal Server Error", "out of memory");
    }
    err = read_body(req, body, PD_WEB_BODY_MAX + 1, &length);
    if (err != ESP_OK) {
        free(body);
        close_connection(req);
        return pd_web_send_error(req, "400 Bad Request", "cannot read the settings document");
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
    /* Result of the read call. */
    esp_err_t err;

    if (req->content_len > PD_WEB_CMD_MAX) {
        close_connection(req);
        *sent = pd_web_send_error(req, "400 Bad Request", "command is larger than 1 KiB");
        return false;
    }
    body = malloc(PD_WEB_CMD_MAX + 1);
    if (body == NULL) {
        *sent = pd_web_send_error(req, "500 Internal Server Error", "out of memory");
        return false;
    }
    err = read_body(req, body, PD_WEB_CMD_MAX + 1, &length);
    if (err != ESP_OK) {
        free(body);
        close_connection(req);
        *sent = pd_web_send_error(req, "400 Bad Request", "cannot read the command");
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
 * slot holds no valid app or the boot data cannot be written. On success sets *restart_ms.
 */
static bool command_boot_inactive(char *message, size_t message_size, uint32_t *restart_ms)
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
    *restart_ms = PD_WEB_RESTART_MS;
    return true;
}

/**
 * Ends a command request: frees the parsed document, sends the error or the success document with the status of
 * the result, and schedules the restart after a successful response.
 */
static esp_err_t command_finish(httpd_req_t *req, cJSON *root, const pd_ext_command_result_t *result,
                                uint32_t restart_ms)
{
    /* Result of the send call. */
    esp_err_t err;

    cJSON_Delete(root);
    if (!result->ok) {
        return pd_web_send_error(req, failure_status_line(result->status),
                                 result->error[0] != '\0' ? result->error : "command failed");
    }
    err = send_ok(req, result->status);
    if (restart_ms > 0) {
        pd_restart_later(restart_ms);
    }
    return err;
}

/**
 * Runs the commands that work in every mode: restart, boot_inactive, wifi_scan, and wifi_retry.
 * In safe mode it refuses every other name, because safe mode runs no light, printer, or settings module.
 * Returns true when it handled the name. It sets *ok false and a reason in message when the command failed.
 */
static bool command_shared(const char *name, bool *ok, char *message, size_t message_size, uint32_t *restart_ms)
{
    /* Result of the called function. */
    esp_err_t err;

    if (pd_bootguard_safe_mode() && strcmp(name, "restart") != 0 && strcmp(name, "boot_inactive") != 0) {
        *ok = false;
        snprintf(message, message_size, "not available in safe mode");
    } else if (strcmp(name, "restart") == 0) {
        *restart_ms = PD_WEB_RESTART_MS;
    } else if (strcmp(name, "boot_inactive") == 0) {
        *ok = command_boot_inactive(message, message_size, restart_ms);
    } else if (strcmp(name, "wifi_scan") == 0) {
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
#if defined(PD_FAMILY_LIGHT) || defined(PD_FAMILY_HEATER)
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
    /* Restart delay requested by the command, zero for none. */
    uint32_t restart_ms = 0;
    /* Result of the called function. */
    esp_err_t err;

    if (!command_read(req, &root, &name, &err)) {
        return err;
    }
    pd_activity();

    if (command_shared(name, &result.ok, result.error, sizeof(result.error), &restart_ms)) {
        /* Handled by the shared commands. */
    } else if (pd_ext_command(name, root, &result)) {
        /* Handled by the extension commands. */
    } else if (strcmp(name, "factory_reset") == 0) {
        err = pd_settings_factory_reset();
        if (err != ESP_OK) {
            result.ok = false;
#ifdef PD_FAMILY_POWER
            if (err == ESP_ERR_NOT_ALLOWED) {
                result.status = 409u; /* The owner gate refused output settings during an update. */
            }
#endif
            snprintf(result.error, sizeof(result.error), "cannot erase the settings: %s",
                     esp_err_to_name(err));
        } else {
            pd_log_event(PD_LOG_INFO, "Factory reset requested");
            restart_ms = PD_WEB_RESTART_MS;
        }
    } else if (strcmp(name, "log_clear") == 0) {
        pd_log_clear();
        /* Sequence number after the clear, taken from the same snapshot as the document. */
        uint32_t cleared_seq = 0;
        /* Full log after the clear. Its lower sequence number tells every open client to drop its old events. */
        char *cleared = build_log_json(true, true, 0, &cleared_seq);
        if (cleared != NULL) {
            ws_broadcast(cleared);
            free(cleared);
        }
        s_last_log_seq = cleared_seq;
    } else {
        result.ok = false;
        result.status = PD_WEB_UNKNOWN_COMMAND_STATUS;
        snprintf(result.error, sizeof(result.error), "unknown command");
    }
    /* A failure of a shared command carries no status of its own: it is a 400. */
    if (!result.ok && result.status < 400u) {
        result.status = 400u;
    }
    return command_finish(req, root, &result, restart_ms);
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
    return pd_web_send_json_owned(req, "200 OK", build_log_json(false, true, 0, NULL));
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

/** Serves GET /api/diagnostics: the read-only device report. */
static esp_err_t handle_diagnostics(httpd_req_t *req)
{
    return pd_web_send_json_owned(req, "200 OK", pd_diag_json());
}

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
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    err = httpd_resp_sendstr(req, response);
    pd_restart_later(PD_WEB_RESTART_MS);
    return err;
}

/**
 * Every HTTP route of the server. The order matters because the first match wins. The diagnostics routes sit before
 * the API catch-all route and register only when the product enables them.
 */
static const httpd_uri_t s_routes[] = {
    {.uri = "/", .method = HTTP_GET, .handler = handle_root},
#ifdef PD_FAMILY_HEATER
    {.uri = "/ws", .method = HTTP_GET, .handler = handle_ws_frame, .is_websocket = true,
     .supported_subprotocol = "chat", .ws_post_handshake_cb = ws_post_handshake},
#else
    {.uri = "/ws", .method = HTTP_GET, .handler = handle_ws_frame, .is_websocket = true},
#endif
    {.uri = "/ota", .method = HTTP_POST, .handler = handle_ota},
    {.uri = "/api/state", .method = HTTP_GET, .handler = handle_state},
    {.uri = "/api/info", .method = HTTP_GET, .handler = handle_info},
    {.uri = "/api/settings", .method = HTTP_GET, .handler = handle_settings_get},
    {.uri = "/api/settings", .method = HTTP_POST, .handler = handle_settings_post},
    {.uri = "/api/command", .method = HTTP_POST, .handler = handle_command},
    {.uri = "/api/wifi/scan", .method = HTTP_GET, .handler = handle_wifi_scan},
#if defined(PD_FAMILY_LIGHT) || defined(PD_FAMILY_HEATER)
    {.uri = "/api/printers", .method = HTTP_GET, .handler = handle_printers},
#endif
    {.uri = "/api/log", .method = HTTP_GET, .handler = handle_log},
    {.uri = "/api/diagnostics", .method = HTTP_GET, .handler = handle_diagnostics},
    {.uri = "/api/diagnostics/flash", .method = HTTP_GET, .handler = handle_diagnostics_flash},
    {.uri = "/generate_204", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/gen_204", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/connecttest.txt", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/ncsi.txt", .method = HTTP_GET, .handler = handle_portal},
};

/**
 * Every fallback route. They register last, so the extension routes and the specific core routes always win.
 * The API catch-all answers JSON 404; the wildcard GET serves the embedded page.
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
    {.uri = "/generate_204", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/gen_204", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/connecttest.txt", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/ncsi.txt", .method = HTTP_GET, .handler = handle_portal},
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

bool pd_web_alive(void)
{
    /* Age of the last liveness run in milliseconds. */
    uint32_t age_ms = uptime_ms() - s_live_ran_ms;

    return s_live_seen && age_ms <= 20000u;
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
    if (atomic_load(&s_ota_active)) {
        /* An upload keeps the HTTP server task busy, so the work item cannot run. Count the task as alive. */
        s_live_ran_ms = now_ms;
        return;
    }
    if (s_live_safe && (uint32_t)(now_ms - s_live_start_ms) >= PD_WEB_SAFE_LIMIT_MS) {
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
    if ((uint32_t)(now_ms - s_live_ran_ms) > PD_WEB_LIVE_LIMIT_MS) {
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
 * Push task and start
 * ---------------------------------------------------------------------------------------- */

/**
 * Push work. Runs in the HTTP server task, at most one item queued or running. Reconciles the clients and greets
 * new ones, sends the state document when the state version changes (at most four times per second) and every five
 * seconds, and sends only new log events. It clears the pending flag on every exit.
 */
static void web_push_work(void *arg)
{
    /* Start of this pass, for the longest-pass diagnostic. */
    int64_t t0 = esp_timer_get_time();
    /* Current time. */
    int64_t now_us;
    /* Current state version. */
    uint32_t version;
    /* True when a client was tracked at entry, before the scan. */
    bool had_clients;
    /* True when the periodic refresh is due. */
    bool periodic;
    /* True when the state changed since the last send. */
    bool changed;
    /* Newest log sequence number. */
    uint32_t seq;
    /* Document for the WebSocket clients. */
    char *json;
    /* True when a native client is tracked: only then is native JSON built. */
    bool has_native;
    /* Duration of this pass in milliseconds. */
    uint32_t ms;

    (void)arg;
    if (s_server == NULL || !atomic_load(&s_push_enabled) || atomic_load(&s_ota_active)) {
        portENTER_CRITICAL(&s_push_mux);
        s_push_pending = false;
        portEXIT_CRITICAL(&s_push_mux);
        return;
    }
    now_us = t0;
    version = pd_state_version();
    had_clients = ws_has_clients();
    has_native = ws_has_native();
    ws_scan_clients(s_server);
#ifdef PD_FAMILY_HEATER
    if (now_us - s_legacy_push_us >= 1000000) {
        ws_push_legacy(s_server);
        s_legacy_push_us = now_us;
    }
#endif
    if (!had_clients || !has_native) {
        s_push_version = version;
        s_push_last_periodic_us = now_us;
        s_last_log_seq = pd_log_seq();
    } else {
        periodic = (now_us - s_push_last_periodic_us) >= PD_WEB_STATE_REFRESH_US;
        changed = (version != s_push_version);
        if ((changed || periodic) && (now_us - s_push_last_state_us) >= PD_WEB_STATE_GAP_US) {
            json = build_state_json(true);
            if (json != NULL) {
                ws_broadcast(json);
                free(json);
                s_push_last_state_us = now_us;
                s_push_version = version;
                if (periodic) {
                    s_push_last_periodic_us = now_us;
                }
            }
        }
        seq = pd_log_seq();
        /* The log_clear command handler sends the cleared log itself and moves the cursor, so only new events remain here. */
        if (seq > s_last_log_seq) {
            /* Sequence number of the delta snapshot, so the cursor matches the events that were sent. */
            uint32_t sent_seq = 0;

            /* Log document with only the new events. */
            json = build_log_json(true, false, s_last_log_seq, &sent_seq);
            if (json != NULL) {
                ws_broadcast(json);
                free(json);
                s_last_log_seq = sent_seq;
            }
        }
    }
    ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    if (ms > s_work_max_ms) {
        s_work_max_ms = ms;
    }
    portENTER_CRITICAL(&s_push_mux);
    s_push_pending = false;
    portEXIT_CRITICAL(&s_push_mux);
}

/**
 * Push timer callback. Runs in the esp_timer task and never blocks: it reserves the one pending slot and queues
 * one push work item for the HTTP server task. A failed queue call frees the slot, so the next tick retries.
 */
static void web_push_tick(void *arg)
{
    /* True when this tick reserved the pending slot. */
    bool reserved = false;
    /* Result of the queue call. */
    esp_err_t err;

    (void)arg;
    if (s_server == NULL || !atomic_load(&s_push_enabled) || atomic_load(&s_ota_active)) {
        return;
    }
    portENTER_CRITICAL(&s_push_mux);
    if (!s_push_pending) {
        s_push_pending = true;
        reserved = true;
    }
    portEXIT_CRITICAL(&s_push_mux);
    if (!reserved) {
        return;
    }
    err = httpd_queue_work(s_server, web_push_work, NULL);
    if (err != ESP_OK) {
        portENTER_CRITICAL(&s_push_mux);
        s_push_pending = false;
        portEXIT_CRITICAL(&s_push_mux);
        ESP_LOGD(TAG, "WebSocket scan work was not queued");
    }
}

/**
 * Initializes the push clocks and starts the periodic push timer. Call it once, after the routes registered and
 * before the liveness check. On failure it leaves the timer deleted and the push disabled.
 */
static esp_err_t web_push_start(void)
{
    /* Periodic timer description. */
    esp_timer_create_args_t args = {
        .callback = web_push_tick,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "ps_web_push",
        .skip_unhandled_events = true,
    };
    /* Result of the timer calls. */
    esp_err_t err;

    s_last_log_seq = pd_log_seq();
    s_push_last_state_us = esp_timer_get_time();
    s_push_last_periodic_us = s_push_last_state_us;
    s_push_version = pd_state_version();
    s_push_pending = false;
    atomic_store(&s_push_enabled, true);
    err = esp_timer_create(&args, &s_push_timer);
    if (err == ESP_OK) {
        err = esp_timer_start_periodic(s_push_timer, (uint64_t)PD_WEB_PUSH_PERIOD_MS * 1000ULL);
    }
    if (err != ESP_OK) {
        atomic_store(&s_push_enabled, false);
        if (s_push_timer != NULL) {
            esp_timer_delete(s_push_timer);
            s_push_timer = NULL;
        }
    }
    return err;
}

/** Returns true when a route is one of the read-only diagnostics routes. */
static bool route_is_diagnostics(const httpd_uri_t *route)
{
    return route->handler == handle_diagnostics || route->handler == handle_diagnostics_flash;
}

/**
 * Registers one route table on the running server. The diagnostics routes register only when diagnostics is true.
 * Adds the number of registered routes to *registered.
 */
static esp_err_t register_routes(const httpd_uri_t *routes, size_t count, bool diagnostics, size_t *registered)
{
    size_t i;      /* Loop index over the route table. */
    esp_err_t err; /* Result of one registration. */

    for (i = 0; i < count; i++) {
        if (!diagnostics && route_is_diagnostics(&routes[i])) {
            continue;
        }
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
 * Starts the HTTP server on port 80. The core routes register first, then the extension routes, then the fallback
 * routes, so a specific route always wins over the API fallback. The diagnostics routes register only when diagnostics is
 * true. Stores the number of registered routes in *registered. Leaves s_server NULL on failure.
 */
static esp_err_t start_server(const httpd_uri_t *routes, size_t count, const httpd_uri_t *ext, size_t ext_count,
                              const httpd_uri_t *tail, size_t tail_count, bool diagnostics, size_t *registered)
{
    /* HTTP server configuration. */
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    /* Result of the start and registration calls. */
    esp_err_t err;

    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
        if (s_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
#ifdef PD_FAMILY_HEATER
    {
        /* Pending slot index. */
        size_t pending;

        for (pending = 0; pending < PD_WEB_HTTPD_SOCKETS; pending++) {
            s_ws_chat_pending[pending] = -1; /* No literal count: the initializer cannot name every slot. */
        }
    }
#endif
    config.server_port = 80;
    config.stack_size = 6144;
    config.max_open_sockets = PD_WEB_HTTPD_SOCKETS;
    config.max_uri_handlers = (uint16_t)(count + ext_count + tail_count); /* Upper bound: diagnostics may stay out. */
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
    err = register_routes(routes, count, diagnostics, registered);
    if (err == ESP_OK && ext != NULL && ext_count != 0) {
        err = register_routes(ext, ext_count, true, registered);
    }
    if (err == ESP_OK && tail != NULL && tail_count != 0) {
        err = register_routes(tail, tail_count, true, registered);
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
    err = start_server(s_routes, sizeof(s_routes) / sizeof(s_routes[0]), ext, ext_count, s_tail_routes,
                       sizeof(s_tail_routes) / sizeof(s_tail_routes[0]), pd_product()->diagnostics, &registered);
    if (err != ESP_OK) {
        return err;
    }
    if (web_push_start() != ESP_OK) {
        ESP_LOGE(TAG, "cannot start the WebSocket push task");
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
    err = start_server(s_safe_routes, sizeof(s_safe_routes) / sizeof(s_safe_routes[0]), NULL, 0, NULL, 0, false,
                       &registered);
    if (err != ESP_OK) {
        return err;
    }
    live_start(true);
    ESP_LOGW(TAG, "safe-mode web server listening on port 80 with %u routes", (unsigned)registered);
    return ESP_OK;
}

/** Reports whether an OTA upload is running. */
bool pd_web_ota_active(void)
{
    /* True while the upload flag is set. */
    bool active = false;

    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        active = atomic_load(&s_ota_active);
        xSemaphoreGive(s_lock);
    }
    return active;
}
