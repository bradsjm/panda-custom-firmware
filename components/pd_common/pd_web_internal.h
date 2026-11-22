/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Private response helpers of the web module that the extension web code uses. Private to components/pd_common.
 * Owner: web. Implemented in pd_web.c.
 */
#pragma once

#include "esp_err.h"
#include "esp_http_server.h"

/** Sends a JSON error document with the given HTTP status line. */
esp_err_t pd_web_send_error(httpd_req_t *req, const char *status, const char *message);
/** Sends one JSON document and frees it. NULL turns into a 500 error. */
esp_err_t pd_web_send_json_owned(httpd_req_t *req, const char *status, char *json);
