/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * WebSocket push module: client tracking, the state and log push timer and work, and the heater stock /ws code.
 * Owner: web. Contract: pd_web_internal.h. The HTTP server task runs every function except the timer callback,
 * which only reserves the one pending work slot. pd_web.c owns the routes, the state and log documents, and
 * the OTA flag that the push reads.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "cJSON.h"
#include "esp_err.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "pd.h"
#include "pd_ext.h"
#include "pd_web_internal.h"

/** Log tag of this module. */
static const char *TAG = "ps_web";

/** Period of the WebSocket push timer in milliseconds. */
#define PD_WEB_PUSH_PERIOD_MS 250
/** Minimum time between two state messages in microseconds. */
#define PD_WEB_STATE_GAP_US 250000
/** Interval of the unconditional state refresh in microseconds. */
#define PD_WEB_STATE_REFRESH_US 5000000

/** Running HTTP server handle, NULL before pd_web_push_start(). */
static httpd_handle_t s_ws_server;
/** Lock for the client list and the push clocks. NULL before pd_web_push_start(). */
static SemaphoreHandle_t s_ws_lock;
/** Tracked client socket numbers, oldest first. */
static int s_ws_fds[PD_WEB_WS_MAX];
/** Number of valid entries in s_ws_fds. */
static size_t s_ws_count;
/** Legacy format flag of each tracked client, parallel to s_ws_fds. */
static bool s_ws_legacy[PD_WEB_WS_MAX];
#ifdef PD_FAMILY_HEATER
/** Sockets whose handshake asked for the chat subprotocol, -1 for a free slot. Guarded by s_ws_lock. */
static int s_ws_chat_pending[PD_WEB_HTTPD_SOCKETS] = {[0 ... PD_WEB_HTTPD_SOCKETS - 1] = -1};
/** Time of the last legacy settings push, in microseconds. */
static int64_t s_legacy_push_us;
#endif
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
/** Removes one socket from the chat-pending set. Guarded by s_ws_lock. Defined after the client list helper. */
static void ws_chat_pending_remove_locked(int fd);
#endif

/** Removes one socket number from the tracked client list. */
static void ws_remove_client(int fd)
{
    /* Loop index over the tracked clients. */
    size_t i;

    if (s_ws_lock == NULL || xSemaphoreTake(s_ws_lock, portMAX_DELAY) != pdTRUE) {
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
    xSemaphoreGive(s_ws_lock);
}

/** Drops a closed socket from the tracked WebSocket clients. Runs in the HTTP server task. */
void pd_web_ws_closed(int fd)
{
    ws_remove_client(fd); /* Also drops the socket from the chat-pending set. */
}

#ifdef PD_FAMILY_HEATER
/** Removes one socket from the chat-pending set. Guarded by s_ws_lock. */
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

    if (s_ws_lock == NULL || xSemaphoreTake(s_ws_lock, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    for (i = 0; i < PD_WEB_HTTPD_SOCKETS; i++) {
        if (s_ws_chat_pending[i] == fd) {
            found = true;
            break;
        }
    }
    xSemaphoreGive(s_ws_lock);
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
esp_err_t pd_web_ws_post_handshake(httpd_req_t *req)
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
            if (s_ws_lock != NULL && xSemaphoreTake(s_ws_lock, portMAX_DELAY) == pdTRUE) {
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
                xSemaphoreGive(s_ws_lock);
            }
            break;
        }
        token = comma != NULL ? comma + 1 : NULL;
    }
    return ESP_OK;
}
#endif

/** Returns true while at least one WebSocket client is tracked. */
static bool ws_has_clients(void)
{
    /* True when the list is not empty. */
    bool any = false;

    if (s_ws_lock != NULL && xSemaphoreTake(s_ws_lock, portMAX_DELAY) == pdTRUE) {
        any = s_ws_count > 0;
        xSemaphoreGive(s_ws_lock);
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

    if (s_ws_lock != NULL && xSemaphoreTake(s_ws_lock, portMAX_DELAY) == pdTRUE) {
        for (i = 0; i < s_ws_count; i++) {
            if (!s_ws_legacy[i]) {
                any = true;
                break;
            }
        }
        xSemaphoreGive(s_ws_lock);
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

    if (s_ws_lock == NULL || xSemaphoreTake(s_ws_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    for (i = 0; i < s_ws_count; i++) {
        if (s_ws_fds[i] == fd) {
            s_ws_legacy[i] = true;
            xSemaphoreGive(s_ws_lock);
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
    xSemaphoreGive(s_ws_lock);
}
#endif

/** Returns true when fd uses the legacy format. */
static bool ws_is_legacy(int fd)
{
    size_t i; /* Client index. */
    bool legacy = false; /* Result. */

    if (s_ws_lock == NULL || xSemaphoreTake(s_ws_lock, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    for (i = 0; i < s_ws_count; i++) {
        if (s_ws_fds[i] == fd) {
            legacy = s_ws_legacy[i];
            break;
        }
    }
    xSemaphoreGive(s_ws_lock);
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

/**
 * Sends the current legacy settings snapshot to every socket. Stock firmware pushes it to every client, so a silent
 * stock reader with no subprotocol gets warehouse_temper too. The native UI ignores frames without a type.
 */
static void ws_push_legacy(httpd_handle_t server)
{
    int fds[PD_WEB_WS_MAX]; /* Client copy. */
    size_t count = 0;       /* Number of clients. */
    size_t i;               /* Client index. */
    char *json;             /* Settings snapshot. */

    if (s_ws_lock == NULL || xSemaphoreTake(s_ws_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    count = s_ws_count;
    memcpy(fds, s_ws_fds, sizeof(fds[0]) * count);
    xSemaphoreGive(s_ws_lock);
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

/** Sends a document to native sockets in a client list copied by the HTTP server task. */
static void ws_send_native(const int *fds, size_t count, const char *json)
{
    /* Loop index over the copy. */
    size_t i;

    for (i = 0; i < count; i++) {
        if (ws_is_legacy(fds[i])) {
            continue;
        }
        /* A tracked fd may have closed and been reused by a plain HTTP client since the scan. */
        if (httpd_ws_get_fd_info(s_ws_server, fds[i]) != HTTPD_WS_CLIENT_WEBSOCKET) {
            ws_remove_client(fds[i]);
            continue;
        }
        if (!ws_send_text(s_ws_server, fds[i], json)) {
            ws_drop_failed(fds[i]);
        }
    }
}

/** Sends one document to every tracked client and drops clients with send errors. */
static void ws_broadcast(const char *json)
{
    /* Copy of the client list used without the lock. */
    int fds[PD_WEB_WS_MAX];
    /* Number of clients in the copy. */
    size_t count = 0;

    if (s_ws_lock == NULL || xSemaphoreTake(s_ws_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    count = s_ws_count;
    memcpy(fds, s_ws_fds, sizeof(fds[0]) * count);
    xSemaphoreGive(s_ws_lock);

    ws_send_native(fds, count, json);
}

/**
 * Reconciles the tracked clients with the sockets the server reports as WebSocket.
 * Sends the first state and the full log to a newly connected client.
 */
static void ws_scan_clients(httpd_handle_t server, bool had_native)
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

    if (s_ws_lock == NULL || xSemaphoreTake(s_ws_lock, portMAX_DELAY) != pdTRUE) {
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
    xSemaphoreGive(s_ws_lock);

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
        /* Shared snapshot boundary for the greeting and any pending events. */
        uint32_t seq = 0;
        /* Pending events for the native clients retained by the scan. */
        char *delta = NULL;

        state_json = pd_web_state_json(true);
        log_json = pd_web_log_json(true, true, s_last_log_seq, &seq, had_native ? &delta : NULL);
        if (state_json == NULL) {
            ESP_LOGW(TAG, "cannot build the first state message");
        }
        if (log_json == NULL) {
            ESP_LOGW(TAG, "cannot build the first log message");
        } else {
            if (delta != NULL) {
                /* New clients occupy the tail of next, even after overflow eviction. */
                ws_send_native(next, next_count - fresh_count, delta);
                free(delta);
            }
            s_last_log_seq = seq;
        }
    }
    for (i = 0; i < fresh_count; i++) {
        if (log_json == NULL && !ws_is_legacy(fresh[i])) {
            /* Retry the greeting next scan before including this client in regular deltas. */
            ws_remove_client(fresh[i]);
            continue;
        }
        /* The fd may have closed and been reused by a plain HTTP client since the scan. */
        if (httpd_ws_get_fd_info(server, fresh[i]) != HTTPD_WS_CLIENT_WEBSOCKET) {
            ws_remove_client(fresh[i]);
            continue;
        }
#ifdef PD_FAMILY_HEATER
        {
            /* Stock settings snapshot. Every new socket gets it, as on stock firmware, because a stock reader may never send a frame. */
            char *hello = pd_ext_legacy_ws_hello();
            /* True when the snapshot send succeeded or had nothing to send. */
            bool sent = true;

            if (hello != NULL) {
                sent = ws_send_legacy(server, fresh[i], hello);
                cJSON_free(hello);
            }
            if (!sent || ws_is_legacy(fresh[i])) {
                continue;
            }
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

/**
 * Handles a frame sent by a WebSocket client.
 * The protocol is server to client only. Connection tracking happens in ws_scan_clients().
 */
esp_err_t pd_web_ws_handler(httpd_req_t *req)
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
        bool selected = false;             /* True when this frame selects the legacy format. */
        char *reply = NULL;                /* Legacy reply, when any. */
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
            (void)ws_send_legacy(s_ws_server, fd, reply);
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

/* ------------------------------------------------------------------------------------------
 * Push timer and work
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
    if (s_ws_server == NULL || !atomic_load(&s_push_enabled) || pd_web_ota_flag()) {
        portENTER_CRITICAL(&s_push_mux);
        s_push_pending = false;
        portEXIT_CRITICAL(&s_push_mux);
        return;
    }
    now_us = t0;
    version = pd_state_version();
    had_clients = ws_has_clients();
    has_native = ws_has_native();
    ws_scan_clients(s_ws_server, has_native);
#ifdef PD_FAMILY_HEATER
    if (now_us - s_legacy_push_us >= 1000000) {
        ws_push_legacy(s_ws_server);
        s_legacy_push_us = now_us;
    }
#endif
    if (!had_clients || !has_native) {
        s_push_version = version;
        s_push_last_periodic_us = now_us;
    } else {
        periodic = (now_us - s_push_last_periodic_us) >= PD_WEB_STATE_REFRESH_US;
        changed = (version != s_push_version);
        if ((changed || periodic) && (now_us - s_push_last_state_us) >= PD_WEB_STATE_GAP_US) {
            json = pd_web_state_json(true);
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
            json = pd_web_log_json(true, false, s_last_log_seq, &sent_seq, NULL);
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
    if (s_ws_server == NULL || !atomic_load(&s_push_enabled) || pd_web_ota_flag()) {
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
    err = httpd_queue_work(s_ws_server, web_push_work, NULL);
    if (err != ESP_OK) {
        portENTER_CRITICAL(&s_push_mux);
        s_push_pending = false;
        portEXIT_CRITICAL(&s_push_mux);
        ESP_LOGD(TAG, "WebSocket scan work was not queued");
    }
}

/**
 * Initializes the push clocks and starts the periodic push timer for the given server. Call it once, after the
 * routes registered and before the liveness check. On failure it leaves the timer deleted and the push disabled.
 */
esp_err_t pd_web_push_start(httpd_handle_t server)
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

    if (s_ws_lock == NULL) {
        s_ws_lock = xSemaphoreCreateMutex();
        if (s_ws_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    s_ws_server = server;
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

/** Stops the push timer and keeps it stopped. */
void pd_web_push_disable(void)
{
    atomic_store(&s_push_enabled, false);
    if (s_push_timer != NULL) {
        esp_timer_stop(s_push_timer);
        esp_timer_delete(s_push_timer);
        s_push_timer = NULL;
    }
}

/** Builds the full log after a clear, broadcasts it, and moves the push cursor to it. */
void pd_web_ws_log_cleared(void)
{
    /* Sequence number of the cleared log, taken from the same snapshot as the document. */
    uint32_t cleared_seq = 0;
    /* Full log after the clear. Its lower sequence number tells every open client to drop its old events. */
    char *cleared = pd_web_log_json(true, true, 0, &cleared_seq, NULL);

    if (cleared != NULL) {
        ws_broadcast(cleared);
        free(cleared);
    }
    if (s_ws_lock != NULL && xSemaphoreTake(s_ws_lock, portMAX_DELAY) == pdTRUE) {
        s_last_log_seq = cleared_seq;
        xSemaphoreGive(s_ws_lock);
    }
}

/** Copies the push statistics: tracked clients, failed sends, and the longest push pass in milliseconds. */
void pd_web_ws_stats(size_t *clients, uint32_t *fails, uint32_t *work_max_ms)
{
    if (s_ws_lock == NULL || xSemaphoreTake(s_ws_lock, portMAX_DELAY) != pdTRUE) {
        return;
    }
    if (clients != NULL) {
        *clients = s_ws_count;
    }
    if (fails != NULL) {
        *fails = s_ws_send_fails;
    }
    if (work_max_ms != NULL) {
        *work_max_ms = s_work_max_ms;
    }
    xSemaphoreGive(s_ws_lock);
}
