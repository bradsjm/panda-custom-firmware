/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * BOOT button on GPIO9. Short press toggles the light. A 5 s hold opens the setup hotspot.
 * Owner: light extension. Contract: pd.h "Button".
 */
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "pd.h"
#include "pd_ext.h"

/** Log tag of this module. */
static const char *TAG = "ps_button";

/** Poll period in milliseconds. */
#define POLL_MS 20
/** Consecutive equal samples needed to accept a level change (3 x 20 ms). */
#define DEBOUNCE_SAMPLES 3
/** A press shorter than this counts as a short press, in microseconds. */
#define SHORT_PRESS_US (1000LL * 1000LL)
/** A press held this long opens the hotspot, in microseconds. */
#define LONG_PRESS_US (5000LL * 1000LL)

/** Button task: polls the pin, debounces it, and reacts to press length. */
static void button_task(void *arg)
{
    bool pressed = false;       /* Debounced state: true while the button is down. */
    bool ignore = false;        /* True while a press that began before boot is not released yet. */
    bool hold_done = false;     /* True after the long-press action ran for this press. */
    int streak = 0;             /* Consecutive samples that differ from the debounced state. */
    int64_t down_us = 0;        /* esp_timer time when the press began. */
    int64_t now;                /* Current time. */
    int64_t held;               /* Press length so far. */
    bool raw;                   /* Raw sample: true when the pin reads low. */

    (void)arg;
    ignore = gpio_get_level(pd_product()->button_gpio) == 0; /* Held at boot, maybe a download-mode press. */
    pressed = ignore;
    if (ignore) {
        ESP_LOGI(TAG, "button held at boot, waiting for release");
    }
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        raw = gpio_get_level(pd_product()->button_gpio) == 0;
        now = esp_timer_get_time();
        if (raw != pressed) {
            if (++streak < DEBOUNCE_SAMPLES) {
                continue;
            }
            streak = 0;
            pressed = raw;
            if (pressed) {
                down_us = now;
                hold_done = false;
                continue;
            }
            /* Released. */
            held = now - down_us;
            if (ignore) {
                ignore = false;
            } else if (!hold_done && held < SHORT_PRESS_US) {
                pd_light_button_short();
            }
            continue;
        }
        streak = 0;
        if (pressed && !ignore && !hold_done && (now - down_us) >= LONG_PRESS_US) {
            hold_done = true;
            pd_activity();
            pd_net_force_ap();
            pd_log_event(PD_LOG_INFO, "Button held: hotspot opened until restart");
        }
    }
}

esp_err_t pd_button_start(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << pd_product()->button_gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };                    /* Pin setup: input with the internal pull-up. */
    esp_err_t err;        /* Result of the GPIO setup. */

    err = gpio_config(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config failed: %s", esp_err_to_name(err));
        return err;
    }
    if (xTaskCreate(button_task, "ps_button", 3072, NULL, 3, NULL) != pdPASS) {
        ESP_LOGE(TAG, "cannot create the button task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
