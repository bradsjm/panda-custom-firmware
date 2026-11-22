/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Host stub of the ESP-IDF HTTP server boundary. It renders a reply with the IDF v5.1.1/v5.5.5 format string
 * "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %d\r\n", then every header in call order, one empty line, and the
 * body, so a test can compare the whole wire reply. Request bodies are scripted: a test sets the bytes, an optional
 * chunk limit, and the offsets where the receive returns a timeout or another error.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "esp_err.h"

/** HTTP methods of the IDF enum; the values matter because the handlers compare against GET and POST. */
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

/** The three receive results the handlers distinguish. */
#define HTTPD_SOCK_ERR_FAIL (-2)
#define HTTPD_SOCK_ERR_TIMEOUT (-3)
/** Tells httpd_resp_send to use strlen. */
#define HTTPD_RESP_USE_STRLEN (-1)
/** Capacity of the captured wire reply. */
#define HTTPD_TEST_WIRE 16384
/** Capacity of one recorded header. */
#define HTTPD_TEST_HDRS 8
/** Capacity of one recorded body copy in the owner fake. */
#define HTTPD_TEST_FRAME 512

/** One scripted request and its captured reply. */
typedef struct httpd_req {
    httpd_method_t method;       /**< Request method. */
    size_t content_len;          /**< Declared body length. */
    const uint8_t *in;           /**< Scripted body bytes. */
    size_t in_len;               /**< Bytes available in in. */
    size_t in_pos;               /**< Receive position. */
    size_t chunk;                /**< Maximum bytes per receive, 0 for no limit. */
    long timeout_at;             /**< Body offset at which recv returns a timeout, -1 for none. */
    long error_at;               /**< Body offset at which recv returns another error, -1 for none. */
    char wire[HTTPD_TEST_WIRE];  /**< Captured reply bytes. */
    size_t wire_len;             /**< Bytes captured. */
    char status[64];             /**< Response status, set before the first send. */
    char type[64];               /**< Response content type, set before the first send. */
    struct {
        char field[32];          /**< Header field. */
        char value[128];         /**< Header value. */
    } hdr[HTTPD_TEST_HDRS];      /**< Extra headers in call order. */
    size_t hdr_count;            /**< Number of extra headers. */
    unsigned sends;              /**< Response send calls. */
} httpd_req_t;

/** One route table entry, with the fields that the compiled product files initialize. */
typedef struct httpd_uri {
    const char *uri;                     /**< Path pattern. */
    httpd_method_t method;               /**< Method. */
    esp_err_t (*handler)(httpd_req_t *r); /**< Handler. */
    void *user_ctx;                      /**< Handler context. */
    bool is_websocket;                   /**< True for a WebSocket route. */
    bool handle_ws_control_frames;       /**< Hand the WebSocket control frames to the handler. */
    const char *supported_subprotocol;   /**< WebSocket subprotocol. */
    void *ws_post_handshake_cb;          /**< WebSocket post-handshake callback. */
} httpd_uri_t;

/** Number of response sends since the test reset it: an owner fake checks that the reply starts after application. */
extern unsigned httpd_test_sends;

esp_err_t httpd_resp_set_status(httpd_req_t *req, const char *status);
esp_err_t httpd_resp_set_type(httpd_req_t *req, const char *type);
esp_err_t httpd_resp_set_hdr(httpd_req_t *req, const char *field, const char *value);
esp_err_t httpd_resp_send(httpd_req_t *req, const char *buf, ssize_t buf_len);
esp_err_t httpd_resp_sendstr(httpd_req_t *req, const char *buf);
int httpd_req_recv(httpd_req_t *req, char *buf, size_t buf_len);
/** Socket of the request: the fake request has none, so -1. */
static inline int httpd_req_to_sockfd(httpd_req_t *req)
{
    (void)req;
    return -1;
}
