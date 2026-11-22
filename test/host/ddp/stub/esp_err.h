/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host test stub of esp_err.h, so pd.h compiles without ESP-IDF. The DDP parser uses no
 * ESP-IDF function or error value; this stub only satisfies the include in pd.h. */
#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
