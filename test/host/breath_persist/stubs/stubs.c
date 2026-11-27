/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/** Host implementation of the stubbed NVS calls of the Breath store suite. */
#include <string.h>

#include "nvs.h"

int fake_nvs_fail_writes, fake_nvs_fail_reads, fake_nvs_write_count, fake_nvs_attempt_count, fake_nvs_opened_n;
int fake_nvs_read_log_n, fake_nvs_write_log_n;
int fake_nvs_commit_count, fake_nvs_fail_commits;
char fake_nvs_fail_read_key[16];
char fake_nvs_opened[8][16];
char fake_nvs_read_log[32][16];
char fake_nvs_write_log[32][16];

/** One stored blob. */
typedef struct {
    char key[16];   /**< Record name. */
    uint8_t data[1024]; /**< Blob bytes. */
    size_t len;     /**< Stored length, 0 when absent. */
} fake_blob_t;

static fake_blob_t s_blobs[8]; /**< Stored records. */

/** Returns the slot of a key, or -1. */
static int blob_slot(const char *key)
{
    int i; /**< Slot index. */

    for (i = 0; i < 8; i++) {
        if (s_blobs[i].len != 0 && strcmp(s_blobs[i].key, key) == 0) {
            return i;
        }
    }
    return -1;
}

/** Stores one blob without touching the counters or the logs. */
static void blob_put(const char *key, const void *data, size_t len)
{
    int i = blob_slot(key); /**< Slot index. */

    if (i < 0) {
        for (i = 0; i < 8; i++) {
            if (s_blobs[i].len == 0) {
                break;
            }
        }
    }
    strncpy(s_blobs[i].key, key, 15);
    memcpy(s_blobs[i].data, data, len);
    s_blobs[i].len = len;
}

void fake_nvs_reset(void)
{
    memset(s_blobs, 0, sizeof(s_blobs));
    fake_nvs_fail_writes = 0;
    fake_nvs_fail_reads = 0;
    fake_nvs_fail_read_key[0] = '\0';
    fake_nvs_write_count = 0;
    fake_nvs_attempt_count = 0;
    fake_nvs_opened_n = 0;
    fake_nvs_read_log_n = 0;
    fake_nvs_write_log_n = 0;
    fake_nvs_commit_count = 0;
    fake_nvs_fail_commits = 0;
}

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)mode;
    if (fake_nvs_opened_n < 8) {
        strncpy(fake_nvs_opened[fake_nvs_opened_n++], ns, 15);
    }
    *h = 1;
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    int i; /**< Slot index. */

    (void)h;
    if (fake_nvs_read_log_n < 32) {
        strncpy(fake_nvs_read_log[fake_nvs_read_log_n++], key, 15);
    }
    i = blob_slot(key);
    if (fake_nvs_fail_reads > 0 &&
        (fake_nvs_fail_read_key[0] == '\0' || strcmp(fake_nvs_fail_read_key, key) == 0)) {
        fake_nvs_fail_reads--;
        return ESP_FAIL;
    }
    if (i < 0) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (out == NULL) {
        *len = s_blobs[i].len;
        return ESP_OK;
    }
    if (*len < s_blobs[i].len) {
        *len = s_blobs[i].len;
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(out, s_blobs[i].data, s_blobs[i].len);
    *len = s_blobs[i].len;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *data, size_t len)
{
    (void)h;
    if (fake_nvs_write_log_n < 32) {
        strncpy(fake_nvs_write_log[fake_nvs_write_log_n++], key, 15);
    }
    fake_nvs_attempt_count++;
    if (fake_nvs_fail_writes > 0) {
        fake_nvs_fail_writes--;
        return ESP_FAIL;
    }
    blob_put(key, data, len);
    fake_nvs_write_count++;
    return ESP_OK;
}

esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *out)
{
    size_t len = 1u; /* One-byte value. */

    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return nvs_get_blob(h, key, out, &len);
}

esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t value)
{
    return nvs_set_blob(h, key, &value, 1u);
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    if (fake_nvs_fail_commits > 0) {
        fake_nvs_fail_commits--;
        return ESP_FAIL;
    }
    fake_nvs_commit_count++;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h)
{
    (void)h;
}

void fake_nvs_seed(const char *key, const void *data, size_t len)
{
    blob_put(key, data, len);
}

size_t fake_nvs_read(const char *key, void *out, size_t cap)
{
    int i = blob_slot(key); /**< Slot index. */

    if (i < 0 || s_blobs[i].len > cap) {
        return 0;
    }
    memcpy(out, s_blobs[i].data, s_blobs[i].len);
    return s_blobs[i].len;
}
