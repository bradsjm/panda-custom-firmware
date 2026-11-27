/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host implementations of the stubbed ESP-IDF calls.
#include <stdlib.h>
#include <string.h>
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "nvs.h"

int fake_nvs_fail_write, fake_nvs_writes, fake_nvs_opened_n;
char fake_nvs_opened[8][16];

// Counting mutexes: the settings suite holds the writer lock and checks the no-wait apply path.
#define PD_STUB_MUTEX_MAX 64
static char s_mutex_held[PD_STUB_MUTEX_MAX];
static int s_mutex_n;

// Returns a fresh mutex handle, or NULL when the small pool is exhausted.
SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    if (s_mutex_n >= PD_STUB_MUTEX_MAX) {
        return NULL;
    }
    return &s_mutex_held[s_mutex_n++];
}

// Takes a mutex. A zero-wait take fails while it is held; a nonzero wait models the acquire.
int xSemaphoreTake(SemaphoreHandle_t h, unsigned t)
{
    char *held = h; // State of the mutex.

    if (h == NULL) {
        return pdFALSE;
    }
    if (*held) {
        return t == 0u ? pdFALSE : pdTRUE; // A nonzero wait models the acquire on this single thread.
    }
    *held = 1;
    return pdTRUE;
}

// Releases a mutex.
int xSemaphoreGive(SemaphoreHandle_t h)
{
    if (h == NULL) {
        return pdFALSE;
    }
    *(char *)h = 0;
    return pdTRUE;
}

// Releases every handle that the previous settings init created, so a restart reuses the pool instead of draining it.
void stub_mutex_reset(void)
{
    memset(s_mutex_held, 0, sizeof(s_mutex_held));
    s_mutex_n = 0;
}

static char *s_store[8];      // One value per namespace slot, key "cfg" only.
static char s_ns[8][16];
static int s_ns_n;
static int s_open_slot[4];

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
    char *v = s_store[h - 1];
    (void)key;
    if (!v) return ESP_ERR_NVS_NOT_FOUND;
    if (!out) { *len = strlen(v) + 1; return ESP_OK; }
    strcpy(out, v);
    return ESP_OK;
}
esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *val) {
    (void)key;
    if (fake_nvs_fail_write) return ESP_FAIL;
    free(s_store[h - 1]);
    s_store[h - 1] = strdup(val);
    fake_nvs_writes++;
    return ESP_OK;
}
esp_err_t nvs_erase_all(nvs_handle_t h) { free(s_store[h - 1]); s_store[h - 1] = NULL; return ESP_OK; }
esp_err_t nvs_erase_key(nvs_handle_t h, const char *key) { (void)key; free(s_store[h - 1]); s_store[h - 1] = NULL; return ESP_OK; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
const char *fake_nvs_text(const char *ns) {
    int i;
    for (i = 0; i < s_ns_n; i++) if (!strcmp(s_ns[i], ns)) return s_store[i];
    return NULL;
}

// Empties the fake flash and its counters, as a blank or erased unit, so a case cannot see a record of another case.
void fake_nvs_reset(void)
{
    int i; // Namespace slot.

    for (i = 0; i < 8; i++) {
        free(s_store[i]);
        s_store[i] = NULL;
        s_ns[i][0] = '\0';
    }
    s_ns_n = 0;
    fake_nvs_fail_write = 0;
    fake_nvs_writes = 0;
    fake_nvs_opened_n = 0;
}

void nvs_close(nvs_handle_t h) { (void)h; }

static int64_t s_now_us;
int64_t esp_timer_get_time(void) { return s_now_us += 1000000; }
esp_err_t esp_timer_create(const esp_timer_create_args_t *a, esp_timer_handle_t *h) { (void)a; *h = (esp_timer_handle_t)1; return ESP_OK; }
esp_err_t esp_timer_start_once(esp_timer_handle_t h, uint64_t us) { (void)h; (void)us; return ESP_OK; }
int fake_restarts;
void esp_restart(void) { fake_restarts++; }
