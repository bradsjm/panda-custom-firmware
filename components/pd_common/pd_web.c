/**
 * Web server module: embedded UI, JSON API, WebSocket push, captive redirects, and OTA.
 * Owner: web. Contract: pd.h "Web server, API, WebSocket, OTA" and docs/API.md.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "cJSON.h"
#include "esp_app_desc.h"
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
#include "pd_ota_check.h"

/** First byte of the gzip-compressed UI image embedded from www/index.html.gz. */
extern const uint8_t index_html_gz_start[] asm("_binary_index_html_gz_start");
/** One past the last byte of the gzip-compressed UI image. */
extern const uint8_t index_html_gz_end[] asm("_binary_index_html_gz_end");

/** Log tag of this module. */
static const char *TAG = "ps_web";

/** Number of WebSocket clients the server tracks. */
#define PD_WEB_WS_MAX 3
/** Number of client sockets the HTTP server holds at once. */
#define PD_WEB_HTTPD_SOCKETS 7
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
/** Number of entries in the shared event log. */
#define PD_WEB_LOG_MAX 32
/** Number of consecutive receive timeouts tolerated before an OTA body is rejected. */
#define PD_WEB_RECV_RETRIES 5
/** Longest time to receive a settings or command body, in milliseconds. */
#define PD_WEB_BODY_MS 5000
/** Delay before a restart requested by the API or OTA, in milliseconds. */
#define PD_WEB_RESTART_MS 1500
/** Period of the WebSocket push task in milliseconds. */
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
/** Lock for the fields shared with the push task. NULL before pd_web_start(). */
static SemaphoreHandle_t s_lock;
/** Tracked client socket numbers, oldest first. */
static int s_ws_fds[PD_WEB_WS_MAX] = {-1, -1, -1};
/** Number of valid entries in s_ws_fds. */
static size_t s_ws_count;
/** True while an OTA upload runs or a successful upload waits for the restart. */
static bool s_ota_active;
/** WebSocket sends that failed since boot. Used only in the HTTP server task. */
static uint32_t s_ws_send_fails;
/** Longest queued work item in milliseconds since boot. Used only in the HTTP server task. */
static uint32_t s_work_max_ms;
/** Sequence number of the last log document sent by the push task. */
static uint32_t s_last_log_seq;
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

/** Settings change bits and the group names used in API responses. */
static const struct {
    uint32_t mask;    /**< Change bit from pd.h. */
    const char *name; /**< Group name from API.md. */
} s_change_groups[] = {
    {PD_CHG_DEVICE, "device"},   {PD_CHG_WIFI, "wifi"},     {PD_CHG_SOURCE, "source"},
    {PD_CHG_PRINTER, "printer"}, {PD_CHG_HA, "ha"},         {PD_CHG_LIGHT, "light"},
};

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

/** Adds an integer member, or null when the value is negative. */
static void add_int_or_null(cJSON *object, const char *name, int32_t value)
{
    if (value < 0) {
        cJSON_AddNullToObject(object, name);
    } else {
        cJSON_AddNumberToObject(object, name, (double)value);
    }
}

/** Adds a float member, or null when the value is not finite. */
static void add_float_or_null(cJSON *object, const char *name, float value)
{
    if (isfinite(value)) {
        cJSON_AddNumberToObject(object, name, (double)value);
    } else {
        cJSON_AddNullToObject(object, name);
    }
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

    if (array == NULL) {
        return;
    }
    for (i = 0; i < sizeof(s_change_groups) / sizeof(s_change_groups[0]); i++) {
        if ((mask & s_change_groups[i].mask) != 0) {
            /* Group name added to the response. */
            cJSON *name = cJSON_CreateString(s_change_groups[i].name);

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

    for (i = 0; i < sizeof(s_change_groups) / sizeof(s_change_groups[0]); i++) {
        if ((mask & s_change_groups[i].mask) != 0) {
            snprintf(names + strlen(names), sizeof(names) - strlen(names), " %s", s_change_groups[i].name);
        }
    }
    ESP_LOGI(TAG, "settings saved, changed:%s", names[0] != '\0' ? names : " none");
}

/* ------------------------------------------------------------------------------------------
 * Response helpers
 * ---------------------------------------------------------------------------------------- */

/** Sends a JSON error document with the given HTTP status line. */
static esp_err_t send_error(httpd_req_t *req, const char *status, const char *message)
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
static esp_err_t send_json_owned(httpd_req_t *req, const char *status, char *json)
{
    /* Result of the send call. */
    esp_err_t err;

    if (json == NULL) {
        return send_error(req, "500 Internal Server Error", "out of memory");
    }
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    err = httpd_resp_send(req, json, strlen(json));
    free(json);
    return err;
}

/** Sends the small success document used by the command endpoint. */
static esp_err_t send_ok(httpd_req_t *req)
{
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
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
    /* Printer snapshot copied from the printer module. */
    pd_printer_snapshot_t printer;
    /* Light status copied from the light module. */
    pd_light_status_t light;
    /* Network status copied from the network module. */
    pd_net_status_t net;
    /* Home Assistant status copied from the HA module. */
    pd_ha_status_t ha;
    /* Sharing status of the bound printer. */
    pd_relay_status_t relay;
    /* Settings copied from the settings module. */
    pd_settings_t settings;
    /* Current LED frame copied from the light module. */
    pd_rgb_t pixels[PD_LED_MAX];
    /* Hex form of the current LED frame, six characters per LED. */
    char frame_hex[PD_LED_MAX * 6 + 1];
    /* Text of the current printer stage. */
    char stage_text[32];
    /* Current esp_timer time in microseconds. */
    int64_t now_us;
    /* LED count returned by the light module. */
    size_t led_count;
    /* Loop index over the LED frame. */
    size_t i;
    /* Root of the state document. */
    cJSON *root;
    /* One nested object of the state document. */
    cJSON *node;
    /* Serialized state document. */
    char *json;

    pd_printer_get(&printer);
    pd_light_status(&light);
    pd_net_status(&net);
    pd_ha_status(&ha);
    pd_relay_status(&relay);
    pd_settings_get(&settings);
    now_us = esp_timer_get_time();

    led_count = pd_light_frame(pixels, PD_LED_MAX);
    if (led_count > PD_LED_MAX) {
        led_count = PD_LED_MAX;
    }
    for (i = 0; i < led_count; i++) {
        snprintf(&frame_hex[i * 6], 7, "%02x%02x%02x", (unsigned)pixels[i].r,
                 (unsigned)pixels[i].g, (unsigned)pixels[i].b);
    }
    frame_hex[led_count * 6] = '\0';

    root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    if (with_type) {
        cJSON_AddStringToObject(root, "type", "state");
    }
    cJSON_AddNumberToObject(root, "uptime_s", (double)(now_us / 1000000));

    node = cJSON_AddObjectToObject(root, "printer");
    if (node == NULL) {
        cJSON_Delete(root);
        return NULL;
    }
    add_string(node, "source", pd_source_name(printer.source));
    add_string(node, "link", pd_link_name(printer.link));
    add_string(node, "phase", pd_phase_name(printer.phase));
    add_int_or_null(node, "progress", printer.progress);
    add_int_or_null(node, "fan", printer.fan);
    add_int_or_null(node, "remaining_min", printer.remaining_min);
    add_int_or_null(node, "layer", printer.layer);
    add_int_or_null(node, "total_layers", printer.total_layers);
    add_float_or_null(node, "nozzle", printer.nozzle);
    add_float_or_null(node, "nozzle_target", printer.nozzle_target);
    add_float_or_null(node, "bed", printer.bed);
    add_float_or_null(node, "bed_target", printer.bed_target);
    add_int_or_null(node, "stage", (int32_t)printer.stage);
    add_string(node, "stage_text", pd_stage_text(printer.stage, stage_text, sizeof(stage_text)));
    cJSON_AddBoolToObject(node, "error", printer.error);
    cJSON_AddBoolToObject(node, "warning", printer.warning);
    cJSON_AddNumberToObject(node, "print_error", (double)printer.print_error);
    add_string(node, "job", printer.job);
    if (printer.last_report_us <= 0) {
        cJSON_AddNullToObject(node, "age_s");
    } else {
        /* Age of the last valid report in seconds, never negative. */
        int64_t age_s = (now_us - printer.last_report_us) / 1000000;

        if (age_s < 0) {
            age_s = 0;
        }
        cJSON_AddNumberToObject(node, "age_s", (double)age_s);
    }
    cJSON_AddNumberToObject(node, "full_wait_s", (double)pd_printer_full_wait_s());
    add_string(node, "name", settings.pr_name);
    add_string(node, "model", settings.pr_model);
    add_string(node, "serial", settings.pr_serial);
    add_string(node, "ip", settings.pr_ip);
    add_string(node, "relay", pd_relay_role_name(relay.role));
    add_string(node, "relay_ip", relay.peer_ip);

    node = cJSON_AddObjectToObject(root, "light");
    if (node == NULL) {
        cJSON_Delete(root);
        return NULL;
    }
    cJSON_AddBoolToObject(node, "power", light.power);
    cJSON_AddBoolToObject(node, "standby", light.standby);
    add_string(node, "state", pd_state_name(light.state));
    cJSON_AddBoolToObject(node, "finish_hold", light.finish_hold);
    if (light.preview) {
        /* Preview description inside the light object. */
        cJSON *preview = cJSON_AddObjectToObject(node, "preview");

        if (preview != NULL) {
            add_string(preview, "state", pd_state_name(light.preview_state));
            cJSON_AddNumberToObject(preview, "left_s", (double)light.preview_left_s);
        }
    } else {
        cJSON_AddNullToObject(node, "preview");
    }
    cJSON_AddBoolToObject(node, "color_test", light.color_test);
    cJSON_AddBoolToObject(node, "stream", light.stream);
    /* Microphone status for music mode: "off", "running", or "failed". */
    add_string(node, "mic", pd_audio_state());
    add_string(node, "frame", frame_hex);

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
static char *build_log_json(bool with_type, bool full, uint32_t seq, uint32_t since_seq)
{
    /* Newest events copied from the log. */
    pd_event_t *events;
    /* Number of events copied. */
    size_t count;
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
    count = pd_log_get(events, PD_WEB_LOG_MAX);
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

/** Kinds of work that the push task hands to the HTTP server task. */
typedef enum {
    WS_OP_SCAN = 0, /**< Find new or closed clients and greet new clients. */
    WS_OP_STATE,    /**< Send one state document to every client. */
    WS_OP_LOG,      /**< Send one log document to every client. */
} ws_op_t;

/** One queued HTTP server work item. */
typedef struct {
    ws_op_t op; /**< Action for the HTTP server task. */
    char *json; /**< Document for STATE and LOG, NULL for SCAN. */
} ws_work_t;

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
            s_ws_count--;
            break;
        }
    }
    xSemaphoreGive(s_lock);
}

/**
 * Closes one server socket and drops it from the tracked WebSocket list.
 * Runs in the HTTP server task in place of the default close handler.
 */
static void web_close_socket(httpd_handle_t hd, int fd)
{
    (void)hd;
    ws_remove_client(fd);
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
            next[next_count++] = old_fd;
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
            next_count--;
        }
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
    state_json = build_state_json(true);
    log_json = build_log_json(true, true, pd_log_seq(), 0);
    if (state_json == NULL) {
        ESP_LOGW(TAG, "cannot build the first state message");
    }
    if (log_json == NULL) {
        ESP_LOGW(TAG, "cannot build the first log message");
    }
    for (i = 0; i < fresh_count; i++) {
        /* The fd may have closed and been reused by a plain HTTP client since the scan. */
        if (httpd_ws_get_fd_info(server, fresh[i]) != HTTPD_WS_CLIENT_WEBSOCKET) {
            ws_remove_client(fresh[i]);
            continue;
        }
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

/** Runs one work item in the HTTP server task. */
static void web_work_fn(void *arg)
{
    /* Work item supplied by the push task. */
    ws_work_t *work = (ws_work_t *)arg;
    /* Start of this work item, for the longest-work diagnostic. */
    int64_t t0 = esp_timer_get_time();
    /* Duration of this work item in milliseconds. */
    uint32_t ms;

    if (work == NULL) {
        return;
    }
    if (work->op == WS_OP_SCAN) {
        ws_scan_clients(s_server);
    } else if (work->json != NULL) {
        ws_broadcast(work->json);
    }
    free(work->json);
    free(work);
    ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    if (ms > s_work_max_ms) {
        s_work_max_ms = ms;
    }
}

/** Queues one work item. Takes ownership of json, also on failure. */
static esp_err_t web_queue_work(ws_op_t op, char *json)
{
    /* Work item passed to the server task. */
    ws_work_t *work = calloc(1, sizeof(*work));
    /* Result of the queue call. */
    esp_err_t err;

    if (work == NULL) {
        free(json);
        return ESP_ERR_NO_MEM;
    }
    work->op = op;
    work->json = json;
    err = httpd_queue_work(s_server, web_work_fn, work);
    if (err != ESP_OK) {
        free(json);
        free(work);
    }
    return err;
}

/* ------------------------------------------------------------------------------------------
 * OTA state
 * ---------------------------------------------------------------------------------------- */

/** Marks an OTA upload as running. Returns false when one is already running. */
static bool ota_flag_begin(void)
{
    /* True when this caller started the upload. */
    bool started = false;

    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        if (!s_ota_active) {
            s_ota_active = true;
            started = true;
        }
        xSemaphoreGive(s_lock);
    }
    return started;
}

/** Clears the OTA flag after a failed upload. */
static void ota_flag_clear(void)
{
    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_ota_active = false;
        xSemaphoreGive(s_lock);
    }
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

/** Serves the gzip-compressed UI from flash in small chunks. */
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
    free(payload);
    return (err == ESP_OK) ? ESP_OK : ESP_FAIL;
}

/** Serves GET /api/state. */
static esp_err_t handle_state(httpd_req_t *req)
{
    return send_json_owned(req, "200 OK", build_state_json(false));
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
        return send_error(req, "500 Internal Server Error", "out of memory");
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
                                  strcmp(inactive_project, pd_product()->stock_project) == 0);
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
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return send_json_owned(req, "200 OK", json);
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
    return send_json_owned(req, "200 OK", json);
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
        return send_error(req, "400 Bad Request", "settings document is larger than 4 KiB");
    }
    body = malloc(PD_WEB_BODY_MAX + 1);
    if (body == NULL) {
        return send_error(req, "500 Internal Server Error", "out of memory");
    }
    err = read_body(req, body, PD_WEB_BODY_MAX + 1, &length);
    if (err != ESP_OK) {
        free(body);
        close_connection(req);
        return send_error(req, "400 Bad Request", "cannot read the settings document");
    }
    err = pd_settings_apply_json(body, length, true, &changed, message, sizeof(message));
    free(body);
    if (err != ESP_OK) {
        return send_error(req, "400 Bad Request",
                          message[0] != '\0' ? message : "settings rejected");
    }

    root = cJSON_CreateObject();
    if (root == NULL) {
        return send_error(req, "500 Internal Server Error", "out of memory");
    }
    log_changed_groups(changed);
    cJSON_AddBoolToObject(root, "ok", true);
    add_changed_groups(root, changed);
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return send_json_owned(req, "200 OK", json);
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
        *sent = send_error(req, "400 Bad Request", "command is larger than 1 KiB");
        return false;
    }
    body = malloc(PD_WEB_CMD_MAX + 1);
    if (body == NULL) {
        *sent = send_error(req, "500 Internal Server Error", "out of memory");
        return false;
    }
    err = read_body(req, body, PD_WEB_CMD_MAX + 1, &length);
    if (err != ESP_OK) {
        free(body);
        close_connection(req);
        *sent = send_error(req, "400 Bad Request", "cannot read the command");
        return false;
    }
    *root = cJSON_ParseWithLength(body, length);
    free(body);
    if (*root == NULL) {
        *sent = send_error(req, "400 Bad Request", "invalid JSON");
        return false;
    }
    cmd = cJSON_GetObjectItemCaseSensitive(*root, "cmd");
    if (!cJSON_IsString(cmd) || cmd->valuestring == NULL) {
        cJSON_Delete(*root);
        *sent = send_error(req, "400 Bad Request", "missing cmd field");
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
 * Ends a command request: frees the parsed document, sends the error or the success document, and schedules the
 * restart after a successful response.
 */
static esp_err_t command_finish(httpd_req_t *req, cJSON *root, bool ok, const char *message, uint32_t restart_ms)
{
    /* Result of the send call. */
    esp_err_t err;

    cJSON_Delete(root);
    if (!ok) {
        return send_error(req, "400 Bad Request", message[0] != '\0' ? message : "command failed");
    }
    err = send_ok(req);
    if (restart_ms > 0) {
        pd_restart_later(restart_ms);
    }
    return err;
}

/**
 * Runs the commands the full and maintenance dispatchers share: restart, boot_inactive, wifi_scan, and wifi_retry.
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
    } else {
        return false;
    }
    return true;
}

/** Serves POST /api/command. */
static esp_err_t handle_command(httpd_req_t *req)
{
    /* Parsed command document. */
    cJSON *root;
    /* Command name, valid until the document is deleted. */
    const char *name;
    /* False when the command was refused. */
    bool ok = true;
    /* Reason for a refused command. */
    char message[96] = "";
    /* Restart delay requested by the command, zero for none. */
    uint32_t restart_ms = 0;
    /* Result of the called function. */
    esp_err_t err;

    if (!command_read(req, &root, &name, &err)) {
        return err;
    }
    pd_activity();

    if (command_shared(name, &ok, message, sizeof(message), &restart_ms)) {
        /* Handled by the shared commands. */
    } else if (strcmp(name, "power") == 0) {
        /* The on member of a power command. */
        cJSON *on = cJSON_GetObjectItemCaseSensitive(root, "on");

        if (!cJSON_IsBool(on)) {
            ok = false;
            snprintf(message, sizeof(message), "power needs a boolean on field");
        } else {
            /* Partial settings document for the light group. */
            char patch[48];
            /* Change mask returned by the settings module. */
            uint32_t changed = 0;

            snprintf(patch, sizeof(patch), "{\"light\":{\"power\":%s}}",
                     cJSON_IsTrue(on) ? "true" : "false");
            err = pd_settings_apply_json(patch, strlen(patch), true, &changed, message,
                                         sizeof(message));
            if (err != ESP_OK) {
                ok = false;
            }
        }
    } else if (strcmp(name, "preview") == 0) {
        /* The state member of a preview command. */
        cJSON *state = cJSON_GetObjectItemCaseSensitive(root, "state");
        /* The seconds member of a preview command. */
        cJSON *seconds = cJSON_GetObjectItemCaseSensitive(root, "seconds");
        /* Parsed light state. */
        pd_state_id_t state_id = PD_ST_IDLE;
        /* Preview duration in seconds. */
        int value = 15;

        if (!cJSON_IsString(state) || !pd_state_parse(state->valuestring, &state_id)) {
            ok = false;
            snprintf(message, sizeof(message), "unknown light state");
        } else {
            if (cJSON_IsNumber(seconds)) {
                value = seconds->valueint;
            }
            if (value < 1 || value > 60) {
                ok = false;
                snprintf(message, sizeof(message), "preview seconds must be 1 to 60");
            } else {
                err = pd_light_preview(state_id, (uint16_t)value);
                if (err != ESP_OK) {
                    ok = false;
                    snprintf(message, sizeof(message), "cannot start the preview: %s",
                             esp_err_to_name(err));
                }
            }
        }
    } else if (strcmp(name, "preview_stop") == 0) {
        pd_light_preview_stop();
    } else if (strcmp(name, "color_test") == 0) {
        err = pd_light_color_test();
        if (err != ESP_OK) {
            ok = false;
            snprintf(message, sizeof(message), "cannot start the color test: %s",
                     esp_err_to_name(err));
        }
    } else if (strcmp(name, "printer_scan") == 0) {
        err = pd_printer_scan_start();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ok = false;
            snprintf(message, sizeof(message), "cannot start the printer scan: %s",
                     esp_err_to_name(err));
        }
    } else if (strcmp(name, "refresh") == 0) {
        err = pd_printer_request_full();
        if (err != ESP_OK) {
            /* Seconds until a full report is allowed again. */
            uint32_t wait_s = pd_printer_full_wait_s();

            ok = false;
            if (wait_s > 0) {
                snprintf(message, sizeof(message), "full report not due for %u s",
                         (unsigned)wait_s);
            } else {
                snprintf(message, sizeof(message), "cannot request a full report: %s",
                         esp_err_to_name(err));
            }
        }
    } else if (strcmp(name, "lighting_reset") == 0) {
        err = pd_settings_reset_lighting();
        if (err != ESP_OK) {
            ok = false;
            snprintf(message, sizeof(message), "cannot reset the lighting: %s",
                     esp_err_to_name(err));
        }
    } else if (strcmp(name, "factory_reset") == 0) {
        err = pd_settings_factory_reset();
        if (err != ESP_OK) {
            ok = false;
            snprintf(message, sizeof(message), "cannot erase the settings: %s",
                     esp_err_to_name(err));
        } else {
            pd_log_event(PD_LOG_INFO, "Factory reset requested");
            restart_ms = PD_WEB_RESTART_MS;
        }
    } else if (strcmp(name, "log_clear") == 0) {
        pd_log_clear();
    } else {
        ok = false;
        snprintf(message, sizeof(message), "unknown command");
    }
    return command_finish(req, root, ok, message, restart_ms);
}

/**
 * Serves POST /api/command in the maintenance firmware: only the shared commands restart, boot_inactive,
 * wifi_scan, and wifi_retry. Safe mode accepts only restart and boot_inactive, as in the status firmware.
 */
static esp_err_t handle_command_maintenance(httpd_req_t *req)
{
    /* Parsed command document. */
    cJSON *root;
    /* Command name, valid until the document is deleted. */
    const char *name;
    /* False when the command was refused. */
    bool ok = true;
    /* Reason for a refused command. */
    char message[96] = "";
    /* Restart delay requested by the command, zero for none. */
    uint32_t restart_ms = 0;
    /* Result of the read call. */
    esp_err_t err;

    if (!command_read(req, &root, &name, &err)) {
        return err;
    }
    pd_activity();

    if (!command_shared(name, &ok, message, sizeof(message), &restart_ms)) {
        if (strcmp(name, "led_test") == 0) {
            /* Expected run time of the LED test. */
            uint32_t duration_ms = 0;

            err = pd_hwprobe_led_test(&duration_ms);
            if (err != ESP_OK) {
                ok = false;
                snprintf(message, sizeof(message), "%s",
                         err == ESP_ERR_INVALID_STATE ? "an LED test or an update is running"
                                                      : "cannot start the LED test");
            } else {
                pd_log_event(PD_LOG_INFO, "LED test started, about %u s", (unsigned)(duration_ms / 1000));
            }
        } else {
            ok = false;
            snprintf(message, sizeof(message), "unknown command");
        }
    }
    return command_finish(req, root, ok, message, restart_ms);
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
        return send_error(req, "500 Internal Server Error", "out of memory");
    }
    count = pd_net_scan_results(networks, PD_WEB_SCAN_MAX, &busy);
    root = cJSON_CreateObject();
    if (root == NULL) {
        free(networks);
        return send_error(req, "500 Internal Server Error", "out of memory");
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
    return send_json_owned(req, "200 OK", json);
}

/** Serves GET /api/printers. */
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
        return send_error(req, "500 Internal Server Error", "out of memory");
    }
    count = pd_printer_scan_results(printers, PD_WEB_PRINTER_MAX, &busy);
    root = cJSON_CreateObject();
    if (root == NULL) {
        free(printers);
        return send_error(req, "500 Internal Server Error", "out of memory");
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
    return send_json_owned(req, "200 OK", json);
}

/** Serves GET /api/log. */
static esp_err_t handle_log(httpd_req_t *req)
{
    return send_json_owned(req, "200 OK", build_log_json(false, true, pd_log_seq(), 0));
}

/** Serves GET /api/audio. ?reset=1 clears the statistics first; ?gain_db=N also queues a gain change. */
static esp_err_t handle_audio(httpd_req_t *req)
{
    /* Query string copy. Both keys fit; a longer query is rejected. */
    char query[64] = "";
    /* Value of the gain_db key. */
    char gain[8] = "";
    /* Value of the reset key. */
    char reset[4] = "";
    /* Requested gain in dB, -1 when absent. */
    long gain_db = -1;
    /* Text after the parsed gain number. */
    char *end = NULL;
    /* Result of the query and reset calls. */
    esp_err_t err;

    err = httpd_req_get_url_query_str(req, query, sizeof(query));
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        return send_error(req, "400 Bad Request", "query is too long");
    }
    err = httpd_query_key_value(query, "gain_db", gain, sizeof(gain));
    if (err == ESP_OK) {
        gain_db = strtol(gain, &end, 10);
    }
    if ((err != ESP_OK && err != ESP_ERR_NOT_FOUND) || (err == ESP_OK && (end == gain || *end != '\0' || gain_db < 0))) {
        return send_error(req, "400 Bad Request", "gain_db must be 0, 6, 12, 18, 24, 30, 36, or 42");
    }
    httpd_query_key_value(query, "reset", reset, sizeof(reset));
    if (gain_db >= 0 || strcmp(reset, "1") == 0) {
        err = pd_audio_reset((int)(gain_db > 42 ? 43 : gain_db));
        if (err == ESP_ERR_INVALID_ARG) {
            return send_error(req, "400 Bad Request", "gain_db must be 0, 6, 12, 18, 24, 30, 36, or 42");
        }
        if (err != ESP_OK) {
            return send_error(req, "409 Conflict", "audio capture is not running");
        }
    }
    return send_json_owned(req, "200 OK", pd_audio_diag_json());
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
    return send_error(req, "404 Not Found", "unknown API path");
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

/** Start of every recovery and maintenance page, up to the page title text. */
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

/** Heading and introduction of the recovery page. */
static const char s_safe_intro[] =
    "<h1>Recovery mode</h1>"
    "<p>The light bar started in safe mode. Upload a firmware file to repair it.</p>";

/** Upload form and restart buttons of the recovery and maintenance pages, then the status line and the script start. */
static const char s_page_actions[] =
    "<h2>Upload firmware</h2>"
    "<input type=file id=f accept=.bin> <button id=u>Upload</button>"
    "<progress id=p value=0 max=100 hidden></progress>"
    "<h2>Other actions</h2>"
    "<button id=r>Restart</button> <button id=b>Boot other slot</button>";

/** Status line and script tag that follow the action buttons. */
static const char s_page_script_open[] = "<p id=m role=status></p><script>";

/** Script of the recovery and maintenance pages up to the device noun of the upload success message. */
static const char s_page_script_a[] =
    "var $=function(i){return document.getElementById(i)},m=$('m');"
    "function say(t){m.textContent=t}"
    "function cmd(c){var x=new XMLHttpRequest();x.open('POST','/api/command');"
    "x.onload=function(){var j={};try{j=JSON.parse(x.responseText)}catch(e){}"
    "say(x.status==200?'Restarting. Reload this page in a few seconds.':j.error||'Failed')};"
    "x.onerror=function(){say('No answer')};x.send(JSON.stringify({cmd:c}))}"
    "$('r').onclick=function(){cmd('restart')};"
    "$('b').onclick=function(){cmd('boot_inactive')};"
    "$('u').onclick=function(){var f=$('f').files[0];if(!f){say('Choose a file first.');return}"
    "var x=new XMLHttpRequest(),p=$('p');x.open('POST','/ota');x.setRequestHeader('OTA-Type','ota_fw');"
    "p.hidden=false;x.upload.onprogress=function(e){if(e.lengthComputable)p.value=100*e.loaded/e.total};"
    "x.onload=function(){say(x.status==200?'Done. The ";

/** Script of the recovery and maintenance pages after the device noun of the upload success message. */
static const char s_page_script_b[] =
    " restarts into the new firmware.':"
    "'Failed: '+x.responseText)};x.onerror=function(){say('Upload failed')};"
    "say('Uploading...');x.send(f)}";

/** End of every recovery and maintenance page. */
static const char s_page_end[] = "</script></body></html>";

/** Wi-Fi form of the maintenance page. The script below posts it to /api/settings. */
static const char s_maint_wifi[] =
    "<h2>Wi-Fi</h2>"
    "<input id=s list=n placeholder=Network autocomplete=off> <datalist id=n></datalist> <button id=sc>Scan</button><br>"
    "<input id=k type=password placeholder=Password autocomplete=off> <button id=w>Save</button>";

/** Diagnostics links of the maintenance page. */
static const char s_maint_links[] =
    "<h2>Diagnostics</h2>"
    "<p><a href=/api/diagnostics>Device report</a><br>"
    "<a href=/api/diagnostics/flash?region=bootloader>Bootloader bytes</a><br>"
    "<a href=/api/diagnostics/flash?region=partition_table>Partition table bytes</a><br>"
    "<a href=/api/diagnostics/flash?region=otadata>Boot selection (otadata) bytes</a></p>";

/** Hardware section of the maintenance page: probe readings and the LED test button. */
static const char s_maint_hw[] =
    "<h2>Hardware</h2>"
    "<button id=hw>Measure</button> <button id=lt>LED test</button><pre id=hwo></pre>";

/**
 * Script of the maintenance page that adds the Wi-Fi scan and save buttons to the shared script.
 * It starts with ";" because the shared script ends with a function expression and no semicolon.
 */
static const char s_maint_script[] =
    ";$('sc').onclick=function(){var x=new XMLHttpRequest();x.open('POST','/api/command');"
    "x.onload=function(){say('Scanning...');setTimeout(function(){var y=new XMLHttpRequest();"
    "y.open('GET','/api/wifi/scan');y.onload=function(){try{var d=$('n'),j=JSON.parse(y.responseText);d.innerHTML='';"
    "j.networks.forEach(function(n){var o=document.createElement('option');o.value=n.ssid;d.appendChild(o)});"
    "say(j.networks.length+' networks found')}catch(e){say('Scan failed')}};y.send()},4000)};"
    "x.send(JSON.stringify({cmd:'wifi_scan'}))};"
    "$('w').onclick=function(){var x=new XMLHttpRequest();x.open('POST','/api/settings');"
    "x.onload=function(){var j={};try{j=JSON.parse(x.responseText)}catch(e){}"
    "say(x.status==200?'Saved. The device joins the network now.':j.error||'Failed')};"
    "x.onerror=function(){say('No answer')};"
    "x.send(JSON.stringify({device:{setup_done:true},wifi:{ssid:$('s').value,password:$('k').value}}))};";

/** Script of the hardware section: shows the probe document and starts the LED test. */
static const char s_maint_hw_script[] =
    "$('hw').onclick=function(){var x=new XMLHttpRequest();x.open('GET','/api/hardware');say('Measuring...');"
    "x.onload=function(){$('hwo').textContent=x.responseText;say(x.status==200?'Measured.':'Failed')};"
    "x.onerror=function(){say('No answer')};x.send()};"
    "$('lt').onclick=function(){var x=new XMLHttpRequest();x.open('POST','/api/command');"
    "x.onload=function(){var j={};try{j=JSON.parse(x.responseText)}catch(e){}"
    "say(x.status==200?'LED test runs for about 30 s. Each string lights one pixel at a time in red, then the "
    "first pixel in red, green, and blue.':j.error||'Failed')};"
    "x.onerror=function(){say('No answer')};x.send(JSON.stringify({cmd:'led_test'}))};";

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
    /* Page pieces in send order. */
    const char *const parts[] = {s_page_head1, "Recovery mode", s_page_head2, s_safe_intro, status,
                                 s_page_actions, s_page_script_open, s_page_script_a, "light bar",
                                 s_page_script_b, s_page_end, NULL};

    snprintf(status, sizeof(status),
             "<dl><dt>Product</dt><dd>%.32s</dd><dt>Version</dt><dd>%.32s</dd>"
             "<dt>Running slot</dt><dd>%.16s</dd><dt>Reason</dt><dd>%.96s</dd></dl>",
             pd_product()->name, desc != NULL ? desc->version : "", running != NULL ? running->label : "",
             pd_bootguard_safe_reason());
    return send_page(req, parts);
}

/** Serves GET / in the maintenance firmware: product, slots, Wi-Fi form, upload, buttons, and diagnostics links. */
static esp_err_t handle_maintenance_root(httpd_req_t *req)
{
    /* Description of the running application. */
    const esp_app_desc_t *desc = esp_app_get_description();
    /* Running application partition. */
    const esp_partition_t *running = esp_ota_get_running_partition();
    /* Inactive application partition, the next update target. */
    const esp_partition_t *inactive;
    /* Description read from the inactive partition. */
    esp_app_desc_t inactive_desc;
    /* Page title, also the heading. */
    char title[64];
    /* Heading and introduction built from the title. */
    char intro[192];
    /* Inactive slot text. */
    char inactive_text[96];
    /* Status list built from the running values. */
    char status[384];
    /* Page pieces in send order. */
    const char *const parts[] = {s_page_head1, title, s_page_head2, intro, status, s_maint_wifi,
                                 s_page_actions, s_maint_hw, s_maint_links, s_page_script_open, s_page_script_a,
                                 "device", s_page_script_b, s_maint_script, s_maint_hw_script, s_page_end, NULL};

    snprintf(title, sizeof(title), "%.40s maintenance", pd_product()->name);
    snprintf(intro, sizeof(intro),
             "<h1>%s</h1><p>Wi-Fi setup, firmware update, and read-only diagnostics.</p>", title);
    if (inactive_app(&inactive, &inactive_desc)) {
        snprintf(inactive_text, sizeof(inactive_text), "%.16s: %.32s %.32s", inactive->label,
                 inactive_desc.project_name, inactive_desc.version);
    } else {
        snprintf(inactive_text, sizeof(inactive_text), "%.16s: no valid app", inactive != NULL ? inactive->label : "none");
    }
    snprintf(status, sizeof(status),
             "<dl><dt>Product</dt><dd>%.32s</dd><dt>Version</dt><dd>%.32s</dd>"
             "<dt>Running slot</dt><dd>%.16s</dd><dt>Inactive slot</dt><dd>%.96s</dd></dl>",
             pd_product()->name, desc != NULL ? desc->version : "", running != NULL ? running->label : "",
             inactive_text);
    return send_page(req, parts);
}

/** Serves GET /api/diagnostics: the read-only device report. */
static esp_err_t handle_diagnostics(httpd_req_t *req)
{
    return send_json_owned(req, "200 OK", pd_diag_json());
}

/** Serves GET /api/hardware: fan signal, button, and LED test state. Takes about 0.5 s to sample the fan pin. */
static esp_err_t handle_hardware(httpd_req_t *req)
{
    if (pd_product()->hwprobe == NULL) {
        return send_error(req, "404 Not Found", "this product has no hardware probe");
    }
    return send_json_owned(req, "200 OK", pd_hwprobe_json());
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
        return send_error(req, "400 Bad Request", "region must be bootloader, partition_table, or otadata");
    }
    buffer = malloc(PD_WEB_DIAG_CHUNK);
    if (buffer == NULL) {
        return send_error(req, "500 Internal Server Error", "out of memory");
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
        return send_error(req, "400 Bad Request", "missing or wrong OTA-Type header");
    }

    update = esp_ota_get_next_update_partition(NULL);
    if (update == NULL) {
        close_connection(req);
        return send_error(req, "500 Internal Server Error", "no inactive application slot");
    }
    if (req->content_len > update->size) {
        close_connection(req);
        return send_error(req, "400 Bad Request", "image is larger than the inactive slot");
    }
    if (!ota_flag_begin()) {
        close_connection(req);
        return send_error(req, "400 Bad Request", "an update is already running");
    }

    pd_light_ota_mode(true);
    buffer = malloc(PD_WEB_OTA_BUF);
    if (buffer == NULL) {
        ota_flag_clear();
        pd_light_ota_mode(false);
        close_connection(req);
        return send_error(req, "500 Internal Server Error", "out of memory");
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
            if (!pd_ota_check_head(head, head_len, esp_app_get_description()->project_name,
                                   pd_product()->stock_project, message, sizeof(message))) {
                err = ESP_ERR_INVALID_ARG;
                status = "400 Bad Request";
                break;
            }
            err = esp_ota_begin(update, OTA_SIZE_UNKNOWN, &ota);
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
        pd_light_ota_mode(false);
        ota_flag_clear();
        pd_log_event(PD_LOG_ERROR, "Firmware update failed: %s",
                     message[0] != '\0' ? message : "unknown error");
        close_connection(req);
        return send_error(req, status, message[0] != '\0' ? message : "firmware update failed");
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

/** Every HTTP route of the server. The order matters because the first match wins. */
static const httpd_uri_t s_routes[] = {
    {.uri = "/", .method = HTTP_GET, .handler = handle_root},
    {.uri = "/ws", .method = HTTP_GET, .handler = handle_ws_frame, .is_websocket = true},
    {.uri = "/ota", .method = HTTP_POST, .handler = handle_ota},
    {.uri = "/api/state", .method = HTTP_GET, .handler = handle_state},
    {.uri = "/api/info", .method = HTTP_GET, .handler = handle_info},
    {.uri = "/api/settings", .method = HTTP_GET, .handler = handle_settings_get},
    {.uri = "/api/settings", .method = HTTP_POST, .handler = handle_settings_post},
    {.uri = "/api/command", .method = HTTP_POST, .handler = handle_command},
    {.uri = "/api/wifi/scan", .method = HTTP_GET, .handler = handle_wifi_scan},
    {.uri = "/api/printers", .method = HTTP_GET, .handler = handle_printers},
    {.uri = "/api/log", .method = HTTP_GET, .handler = handle_log},
    {.uri = "/api/audio", .method = HTTP_GET, .handler = handle_audio},
    {.uri = "/generate_204", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/gen_204", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/connecttest.txt", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/ncsi.txt", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/api/*", .method = HTTP_ANY, .handler = handle_api_not_found},
    {.uri = "/*", .method = HTTP_GET, .handler = handle_not_found},
};

/** Every HTTP route of the safe-mode server. It shares the OTA, info, and redirect handlers and uses the maintenance command handler. */
static const httpd_uri_t s_safe_routes[] = {
    {.uri = "/", .method = HTTP_GET, .handler = handle_safe_root},
    {.uri = "/ota", .method = HTTP_POST, .handler = handle_ota},
    {.uri = "/api/info", .method = HTTP_GET, .handler = handle_info},
    {.uri = "/api/command", .method = HTTP_POST, .handler = handle_command_maintenance},
    {.uri = "/generate_204", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/gen_204", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/connecttest.txt", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/ncsi.txt", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/api/*", .method = HTTP_ANY, .handler = handle_api_not_found},
    {.uri = "/*", .method = HTTP_GET, .handler = handle_not_found},
};

/** Every HTTP route of the maintenance server. The order matters because the first match wins. */
static const httpd_uri_t s_maint_routes[] = {
    {.uri = "/", .method = HTTP_GET, .handler = handle_maintenance_root},
    {.uri = "/ota", .method = HTTP_POST, .handler = handle_ota},
    {.uri = "/api/info", .method = HTTP_GET, .handler = handle_info},
    {.uri = "/api/settings", .method = HTTP_GET, .handler = handle_settings_get},
    {.uri = "/api/settings", .method = HTTP_POST, .handler = handle_settings_post},
    {.uri = "/api/command", .method = HTTP_POST, .handler = handle_command_maintenance},
    {.uri = "/api/wifi/scan", .method = HTTP_GET, .handler = handle_wifi_scan},
    {.uri = "/api/diagnostics", .method = HTTP_GET, .handler = handle_diagnostics},
    {.uri = "/api/diagnostics/flash", .method = HTTP_GET, .handler = handle_diagnostics_flash},
    {.uri = "/api/hardware", .method = HTTP_GET, .handler = handle_hardware},
    {.uri = "/generate_204", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/gen_204", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/connecttest.txt", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/ncsi.txt", .method = HTTP_GET, .handler = handle_portal},
    {.uri = "/api/*", .method = HTTP_ANY, .handler = handle_api_not_found},
    {.uri = "/*", .method = HTTP_GET, .handler = handle_not_found},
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
    if (s_ota_active) {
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
 * Push task. Detects client changes, sends the state document when the state version changes
 * (at most four times per second) and every five seconds, and sends only new log events.
 */
static void web_push_task(void *arg)
{
    /* esp_timer time of the last state send. */
    int64_t last_state_us;
    /* esp_timer time of the last periodic state send. */
    int64_t last_periodic_us;
    /* esp_timer time of the next client scan. */
    int64_t next_scan_us;
    /* State version at the last send. */
    uint32_t last_version;

    (void)arg;
    last_state_us = esp_timer_get_time();
    last_periodic_us = last_state_us;
    next_scan_us = last_state_us;
    last_version = pd_state_version();

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(PD_WEB_PUSH_PERIOD_MS));
        if (pd_web_ota_active()) {
            continue;
        }
        /* Current time and state version. */
        int64_t now_us = esp_timer_get_time();
        /* Current state version. */
        uint32_t version = pd_state_version();

        if (now_us >= next_scan_us) {
            if (web_queue_work(WS_OP_SCAN, NULL) != ESP_OK) {
                ESP_LOGD(TAG, "WebSocket scan work was not queued");
            }
            next_scan_us = now_us + (int64_t)PD_WEB_PUSH_PERIOD_MS * 1000;
        }
        if (!ws_has_clients()) {
            last_version = version;
            last_periodic_us = now_us;
            s_last_log_seq = pd_log_seq();
            continue;
        }
        /* True when the periodic refresh is due. */
        bool periodic = (now_us - last_periodic_us) >= PD_WEB_STATE_REFRESH_US;
        /* True when the state changed since the last send. */
        bool changed = (version != last_version);

        if ((changed || periodic) && (now_us - last_state_us) >= PD_WEB_STATE_GAP_US) {
            /* State document for the WebSocket clients. */
            char *json = build_state_json(true);

            if (json != NULL && web_queue_work(WS_OP_STATE, json) == ESP_OK) {
                last_state_us = now_us;
                last_version = version;
                if (periodic) {
                    last_periodic_us = now_us;
                }
            }
        }
        /* Newest log sequence number. */
        uint32_t seq = pd_log_seq();

        if (seq < s_last_log_seq) {
            /* The log was cleared. Send the full log so clients drop the old events. */
            char *json = build_log_json(true, true, seq, 0);

            if (json == NULL || web_queue_work(WS_OP_LOG, json) == ESP_OK) {
                s_last_log_seq = seq;
            }
        } else if (seq > s_last_log_seq) {
            /* Log document with only the new events. */
            char *json = build_log_json(true, false, seq, s_last_log_seq);

            if (json != NULL && web_queue_work(WS_OP_LOG, json) == ESP_OK) {
                s_last_log_seq = seq;
            }
        }
    }
}

/** Starts the HTTP server on port 80 with the given route table. Leaves s_server NULL on failure. */
static esp_err_t start_server(const httpd_uri_t *routes, size_t count)
{
    /* HTTP server configuration. */
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    /* Result of the start and registration calls. */
    esp_err_t err;
    /* Loop index over the route table. */
    size_t i;

    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
        if (s_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    config.server_port = 80;
    config.stack_size = 6144;
    config.max_open_sockets = PD_WEB_HTTPD_SOCKETS;
    config.max_uri_handlers = (uint16_t)count;
    config.lru_purge_enable = true;
    /* TCP keep-alive closes a socket whose peer vanished (for example a phone that left Wi-Fi) in about 20 s. */
    config.keep_alive_enable = true;
    config.keep_alive_idle = 5;
    config.keep_alive_interval = 5;
    config.keep_alive_count = 3;
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.close_fn = web_close_socket; /* Drop a closed WebSocket fd before its number is reused. */

    err = httpd_start(&s_server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "cannot start the web server: %s", esp_err_to_name(err));
        s_server = NULL;
        return err;
    }
    for (i = 0; i < count; i++) {
        err = httpd_register_uri_handler(s_server, &routes[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "cannot register %s: %s", routes[i].uri, esp_err_to_name(err));
            httpd_stop(s_server);
            s_server = NULL;
            return err;
        }
    }
    return ESP_OK;
}

/** Starts the HTTP server, the WebSocket push task, and the liveness check. */
esp_err_t pd_web_start(void)
{
    /* Result of the start calls. */
    esp_err_t err;

    if (s_server != NULL) {
        return ESP_OK;
    }
    err = start_server(s_routes, sizeof(s_routes) / sizeof(s_routes[0]));
    if (err != ESP_OK) {
        return err;
    }
    s_last_log_seq = pd_log_seq();
    if (xTaskCreate(web_push_task, "ps_web_push", 5120, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "cannot start the WebSocket push task");
        httpd_stop(s_server);
        s_server = NULL;
        return ESP_ERR_NO_MEM;
    }
    live_start(false);
    ESP_LOGI(TAG, "web server listening on port 80 with %u routes",
             (unsigned)(sizeof(s_routes) / sizeof(s_routes[0])));
    return ESP_OK;
}

/** Starts the safe-mode HTTP server and the liveness check. It starts no push task. */
esp_err_t pd_web_start_safe(void)
{
    /* Result of the start call. */
    esp_err_t err;

    if (s_server != NULL) {
        return ESP_OK;
    }
    err = start_server(s_safe_routes, sizeof(s_safe_routes) / sizeof(s_safe_routes[0]));
    if (err != ESP_OK) {
        return err;
    }
    live_start(true);
    ESP_LOGW(TAG, "safe-mode web server listening on port 80 with %u routes",
             (unsigned)(sizeof(s_safe_routes) / sizeof(s_safe_routes[0])));
    return ESP_OK;
}

/** Starts the maintenance HTTP server and the liveness check without the safe-mode limit. It starts no push task. */
esp_err_t pd_web_start_maintenance(void)
{
    /* Result of the start call. */
    esp_err_t err;

    if (s_server != NULL) {
        return ESP_OK;
    }
    err = start_server(s_maint_routes, sizeof(s_maint_routes) / sizeof(s_maint_routes[0]));
    if (err != ESP_OK) {
        return err;
    }
    live_start(false);
    ESP_LOGI(TAG, "maintenance web server listening on port 80 with %u routes",
             (unsigned)(sizeof(s_maint_routes) / sizeof(s_maint_routes[0])));
    return ESP_OK;
}

/** Reports whether an OTA upload is running. */
bool pd_web_ota_active(void)
{
    /* True while the upload flag is set. */
    bool active = false;

    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        active = s_ota_active;
        xSemaphoreGive(s_lock);
    }
    return active;
}
