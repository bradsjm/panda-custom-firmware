/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host stub of esp_http_server.h. Only the types and calls of the light web extension are declared. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

/** Opaque HTTP request type, the same type that the strict header declares. */
typedef struct httpd_req httpd_req_t;

/** HTTP methods of the IDF enum. */
typedef enum {
    HTTP_ANY = 0,
    HTTP_GET,
    HTTP_HEAD,
    HTTP_POST,
    HTTP_PUT,
    HTTP_DELETE,
    HTTP_OPTIONS,
    HTTP_TRACE,
    HTTP_CONNECT,
    HTTP_PATCH,
} httpd_method_t;

/** One route table entry, with the fields that the light route table initializes. */
typedef struct httpd_uri {
    const char *uri;                      /**< Path pattern. */
    httpd_method_t method;                /**< Method. */
    esp_err_t (*handler)(httpd_req_t *r); /**< Handler. */
    void *user_ctx;                       /**< Handler context. */
    bool is_websocket;                    /**< True for a WebSocket route. */
    bool handle_ws_control_frames;        /**< Hand the WebSocket control frames to the handler. */
    const char *supported_subprotocol;    /**< WebSocket subprotocol. */
    void *ws_post_handshake_cb;           /**< WebSocket post-handshake callback. */
} httpd_uri_t;

/** Reads the query string of a request. */
esp_err_t httpd_req_get_url_query_str(httpd_req_t *req, char *buf, size_t buf_len);
/** Reads one key of a query string. */
esp_err_t httpd_query_key_value(const char *query, const char *key, char *val, size_t val_size);
