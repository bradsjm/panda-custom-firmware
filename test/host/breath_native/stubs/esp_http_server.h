/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Breath native host suite: capture the heater route's response at the HTTP server boundary.
 * Ring tests cannot detect a handler that sends a partial document or accepts invalid query values.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "esp_err.h"

#define HTTP_GET 1

typedef struct httpd_req {
    const char *query;
    const char *error_status;
    const char *type;
    bool no_store;
    char body[8192];
} httpd_req_t;

typedef struct httpd_uri {
    const char *uri;
    int method;
    esp_err_t (*handler)(httpd_req_t *req);
} httpd_uri_t;

static inline size_t httpd_req_get_url_query_len(httpd_req_t *req)
{
    return strlen(req->query);
}

static inline esp_err_t httpd_req_get_url_query_str(httpd_req_t *req, char *buf, size_t size)
{
    return snprintf(buf, size, "%s", req->query) < (int)size ? ESP_OK : ESP_FAIL;
}

static inline esp_err_t httpd_resp_set_type(httpd_req_t *req, const char *type)
{
    req->type = type;
    return ESP_OK;
}

static inline esp_err_t httpd_resp_set_hdr(httpd_req_t *req, const char *key, const char *value)
{
    req->no_store = strcmp(key, "Cache-Control") == 0 && strcmp(value, "no-store") == 0;
    return ESP_OK;
}

static inline esp_err_t httpd_resp_send(httpd_req_t *req, const char *body, size_t len)
{
    if (len >= sizeof(req->body)) {
        return ESP_FAIL;
    }
    memcpy(req->body, body, len);
    req->body[len] = '\0';
    return ESP_OK;
}
