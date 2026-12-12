/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host implementations of the stubbed ESP-IDF calls.
#include <stdlib.h>
#include <string.h>
#include "esp_mac.h"
#include "esp_timer.h"
#include "nvs.h"

#define STORE_NS_MAX 8  // Namespace slots of the fake flash.
#define STORE_KEY_MAX 4 // Key slots of one namespace.

int fake_nvs_fail_write, fake_nvs_writes, fake_nvs_opened_n;
/** Runs the competing upload admission during an NVS write, if set. */
void (*fake_nvs_on_write)(void);
char fake_nvs_opened[8][16];
static char *s_store[STORE_NS_MAX][STORE_KEY_MAX]; // One value per (namespace, key) slot.
static char s_key[STORE_NS_MAX][STORE_KEY_MAX][16]; // Key name of each slot, empty when unused.
static char s_ns[8][16];
static int s_ns_n;
static int s_open_slot[4];

/* Returns the index of key in the namespace slot, or -1 when it is absent. */
static int key_find(int slot, const char *key) {
    int i;
    for (i = 0; i < STORE_KEY_MAX; i++) if (s_key[slot][i][0] && !strcmp(s_key[slot][i], key)) return i;
    return -1;
}

/* Returns the index of key in the namespace slot, and claims a free slot when it is absent, or -1 when full. */
static int key_claim(int slot, const char *key) {
    int i = key_find(slot, key);
    if (i >= 0) return i;
    for (i = 0; i < STORE_KEY_MAX; i++) if (!s_key[slot][i][0]) { strcpy(s_key[slot][i], key); return i; }
    return -1;
}

int esp_read_mac(uint8_t *mac, esp_mac_type_t type) {
    static const uint8_t m[6] = {0x18, 0x8b, 0x0e, 0xaf, 0xda, 0xf0};
    (void)type;
    memcpy(mac, m, 6);
    return 0;
}

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h) {
    int i, seen = 0;
    for (i = 0; i < fake_nvs_opened_n; i++) if (!strcmp(fake_nvs_opened[i], ns)) seen = 1;
    if (!seen && fake_nvs_opened_n < 8) strcpy(fake_nvs_opened[fake_nvs_opened_n++], ns);
    for (i = 0; i < s_ns_n; i++) if (!strcmp(s_ns[i], ns)) break;
    if (i == s_ns_n) {
        if (mode == NVS_READONLY) return ESP_ERR_NVS_NOT_FOUND;
        strcpy(s_ns[s_ns_n++], ns);
    }
    s_open_slot[0] = i;
    *h = (nvs_handle_t)(i + 1);
    return ESP_OK;
}
esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *len) {
    int i = key_find((int)h - 1, key);
    char *v = i >= 0 ? s_store[h - 1][i] : NULL;
    if (!v) return ESP_ERR_NVS_NOT_FOUND;
    if (!out) { *len = strlen(v) + 1; return ESP_OK; }
    strcpy(out, v);
    return ESP_OK;
}
esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *val) {
    int i;
    if (fake_nvs_on_write) fake_nvs_on_write();
    if (fake_nvs_fail_write) return ESP_FAIL;
    i = key_claim((int)h - 1, key);
    if (i < 0) return ESP_FAIL;
    free(s_store[h - 1][i]);
    s_store[h - 1][i] = strdup(val);
    fake_nvs_writes++;
    return ESP_OK;
}
esp_err_t nvs_erase_all(nvs_handle_t h) {
    int i;
    for (i = 0; i < STORE_KEY_MAX; i++) {
        free(s_store[h - 1][i]);
        s_store[h - 1][i] = NULL;
        s_key[h - 1][i][0] = '\0';
    }
    return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key) {
    int i = key_find((int)h - 1, key);
    if (i < 0 || !s_store[h - 1][i]) return ESP_ERR_NVS_NOT_FOUND;
    free(s_store[h - 1][i]);
    s_store[h - 1][i] = NULL;
    s_key[h - 1][i][0] = '\0';
    return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
/* Stored text of key "cfg" of a namespace, the settings record. */
const char *fake_nvs_text(const char *ns) {
    int i;
    for (i = 0; i < s_ns_n; i++) if (!strcmp(s_ns[i], ns)) {
        int k = key_find(i, "cfg");
        return k >= 0 ? s_store[i][k] : NULL;
    }
    return NULL;
}
/* Stored text of one key of one namespace, or NULL when none. */
const char *fake_nvs_key_text(const char *ns, const char *key) {
    int i, k;
    for (i = 0; i < s_ns_n; i++) if (!strcmp(s_ns[i], ns)) {
        k = key_find(i, key);
        return k >= 0 ? s_store[i][k] : NULL;
    }
    return NULL;
}
void nvs_close(nvs_handle_t h) { (void)h; }

/** Simulated time for the deferred save deadline. */
int64_t fake_now_us;
int64_t esp_timer_get_time(void) { return fake_now_us += 1000000; }
esp_err_t esp_timer_create(const esp_timer_create_args_t *a, esp_timer_handle_t *h) { (void)a; *h = (esp_timer_handle_t)1; return ESP_OK; }
/** Restart delay passed to the timer, zero before scheduling. */
uint64_t fake_restart_us;
esp_err_t esp_timer_start_once(esp_timer_handle_t h, uint64_t us) { (void)h; fake_restart_us = us; return ESP_OK; }
int fake_restarts;
void esp_restart(void) { fake_restarts++; }
