/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host stub of esp_http_server.h. Only the types and calls of the light web extension are declared. */
#pragma once

#include <stddef.h>

#include "esp_err.h"

/** Opaque HTTP request type, the same type that the strict header declares. */
typedef struct httpd_req httpd_req_t;

/** Reads the query string of a request. */
esp_err_t httpd_req_get_url_query_str(httpd_req_t *req, char *buf, size_t buf_len);
/** Reads one key of a query string. */
esp_err_t httpd_query_key_value(const char *query, const char *key, char *val, size_t val_size);
