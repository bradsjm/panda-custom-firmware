/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Private web interface of the core: the JSON response helpers that the extension web code uses, the shared
 * WebSocket limits, and the WebSocket push interface between pd_web.c and pd_web_ws.c.
 * Owner: web. Implemented in pd_web.c (responses, state and log documents, OTA flag) and pd_web_ws.c (the rest).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "esp_http_server.h"

#ifndef ESP_PLATFORM
/** Server handle of the IDF shape. The host stubs omit it, so the private web interface declares it here. */
typedef void *httpd_handle_t;
#endif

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

/** Sends a JSON error document with the given HTTP status line. */
esp_err_t pd_web_send_error(httpd_req_t *req, const char *status, const char *message);
/** Sends one JSON document and frees it. NULL turns into a 500 error. */
esp_err_t pd_web_send_json_owned(httpd_req_t *req, const char *status, char *json);
/** Builds the state document used by GET /api/state and the state WebSocket message. The caller frees it. */
char *pd_web_state_json(bool with_type);
/** Builds a full log or delta. With a full log, delta_out optionally receives the pending delta
 * from the same snapshot, or NULL if none. The caller frees both documents. */
char *pd_web_log_json(bool with_type, bool full, uint32_t since, uint32_t *seq, char **delta_out);
/** Returns true while an OTA upload runs. Atomic read of the upload flag for the push timer. */
bool pd_web_ota_flag(void);
/** Handles a frame sent by a WebSocket client. The protocol is server to client only. */
esp_err_t pd_web_ws_handler(httpd_req_t *req);
#ifdef PD_FAMILY_HEATER
/** Classifies a WebSocket handshake: a client that names the chat subprotocol becomes a stock legacy client. */
esp_err_t pd_web_ws_post_handshake(httpd_req_t *req);
#endif
/** Drops a closed socket from the tracked WebSocket clients. */
void pd_web_ws_closed(int fd);
/** Initializes the push clocks and starts the periodic push timer for the given server. */
esp_err_t pd_web_push_start(httpd_handle_t server);
/** Stops the push timer and keeps it stopped. */
void pd_web_push_disable(void);
/** Builds the full log after a clear, broadcasts it, and moves the push cursor to it. */
void pd_web_ws_log_cleared(void);
/** Copies the push statistics: tracked clients, failed sends, and the longest push pass in milliseconds. */
void pd_web_ws_stats(size_t *clients, uint32_t *fails, uint32_t *work_max_ms);
