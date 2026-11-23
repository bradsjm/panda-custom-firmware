/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of nvs.h: an in-memory string store with failure injection and a namespace log. Values are kept per
// (namespace, key), so the settings record "cfg" and the boot guard history "boots" are separate entries.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
typedef uint32_t nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h);
esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *len);
esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *val);
esp_err_t nvs_erase_all(nvs_handle_t h);
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key);
esp_err_t nvs_commit(nvs_handle_t h);
void nvs_close(nvs_handle_t h);
// Test controls.
extern int fake_nvs_fail_write;       // When nonzero, nvs_set_str fails.
extern int fake_nvs_writes;           // Count of successful nvs_set_str calls.
extern char fake_nvs_opened[8][16];   // Names of every namespace ever opened.
extern int fake_nvs_opened_n;         // Number of entries in fake_nvs_opened.
const char *fake_nvs_text(const char *ns); // Stored "cfg" text of a namespace, or NULL when none.
const char *fake_nvs_key_text(const char *ns, const char *key); // Stored text of one key, or NULL when none.
