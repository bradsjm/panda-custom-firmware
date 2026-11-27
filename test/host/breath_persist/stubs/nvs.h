/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/** Host stub of nvs.h: an in-memory blob store with failure injection and key logs. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
typedef uint32_t nvs_handle_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h);
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len);
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *data, size_t len);
esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *out);
esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t value);
esp_err_t nvs_commit(nvs_handle_t h);
void nvs_close(nvs_handle_t h);
/* Test controls. Keys are the bare record names, as the store uses one namespace. */
extern int fake_nvs_fail_writes;    /* Failures still to inject; counts down. */
extern int fake_nvs_fail_reads;     /* Read failures still to inject; counts down. */
extern char fake_nvs_fail_read_key[16]; /* Key whose read fails; empty applies to every key. */
extern int fake_nvs_write_count;    /* Number of successful blob writes. */
extern int fake_nvs_attempt_count;  /* Number of set_blob attempts. */
extern char fake_nvs_opened[8][16]; /* Every namespace opened, in order. */
extern int fake_nvs_opened_n;       /* Number of entries. */
extern char fake_nvs_read_log[32][16];  /* Every key passed to nvs_get_blob, in order. */
extern int fake_nvs_read_log_n;         /* Number of read-log entries. */
extern char fake_nvs_write_log[32][16]; /* Every key attempted by nvs_set_blob, in order. */
extern int fake_nvs_write_log_n;        /* Number of write-log entries. */
extern int fake_nvs_commit_count;       /* Number of successful commits. */
extern int fake_nvs_fail_commits;       /* Commit failures still to inject; counts down. */
/** Seeds a record without counting it as a write of the module under test. */
void fake_nvs_seed(const char *key, const void *data, size_t len);
/** Copies a stored record back. Returns 0 when the key is absent or too large for cap. */
size_t fake_nvs_read(const char *key, void *out, size_t cap);
void fake_nvs_reset(void);
