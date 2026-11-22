/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host stub of esp_http_server.h. Only the call of the printer route is declared. */
#pragma once

#include "esp_err.h"

/** Opaque HTTP request type. */
typedef struct httpd_req httpd_req_t;

/** Sends one string response. */
esp_err_t httpd_resp_sendstr(httpd_req_t *req, const char *str);
