/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Minimal esp_err.h for host builds of the pure effect engine. The engine uses
 * no ESP-IDF function or error value; this stub only satisfies the include in ps.h. */
#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
