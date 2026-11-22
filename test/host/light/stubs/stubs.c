/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host implementations of the stubbed ESP-IDF calls: the fake clock and the recording LED strips.
#include <string.h>
#include "esp_system.h"
#include "esp_timer.h"
#include "led_strip.h"

int64_t fake_now_us;
int64_t esp_timer_get_time(void) { return fake_now_us; }
esp_err_t esp_timer_create(const esp_timer_create_args_t *a, esp_timer_handle_t *h) { (void)a; *h = (esp_timer_handle_t)1; return ESP_OK; }
esp_err_t esp_timer_start_once(esp_timer_handle_t h, uint64_t us) { (void)h; (void)us; return ESP_OK; }
void esp_restart(void) {}

static struct led_strip_t s_pool[2];
static int s_pool_n;
esp_err_t led_strip_new_rmt_device(const led_strip_config_t *cfg, const led_strip_rmt_config_t *rmt, led_strip_handle_t *out) {
    (void)cfg; (void)rmt;
    *out = &s_pool[s_pool_n++];
    return ESP_OK;
}
esp_err_t led_strip_del(led_strip_handle_t strip) { (void)strip; return ESP_OK; }
esp_err_t led_strip_set_pixel(led_strip_handle_t strip, uint32_t index, uint32_t red, uint32_t green, uint32_t blue) {
    if (index >= FAKE_LED_MAX) return ESP_ERR_INVALID_ARG;
    strip->px[index][0] = (uint8_t)red;
    strip->px[index][1] = (uint8_t)green;
    strip->px[index][2] = (uint8_t)blue;
    return ESP_OK;
}
esp_err_t led_strip_refresh(led_strip_handle_t strip) { (void)strip; return ESP_OK; }
esp_err_t led_strip_clear(led_strip_handle_t strip) { memset(strip->px, 0, sizeof(strip->px)); return ESP_OK; }
