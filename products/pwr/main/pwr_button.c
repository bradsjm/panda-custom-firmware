/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * User button driver. See pwr_button.h.
 * Owner: PWR integration.
 */
#include <stdbool.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "pd.h"
#include "pd_ext.h"
#include "pwr_board.h"
#include "pwr_button.h"
#include "pwr_button_logic.h"
#include "pwr_control.h"

/** Log tag of the button. */
static const char *TAG = "pwr_btn";

/** Interrupt handler of both button edges: it only wakes the owner, which samples and debounces. */
static void button_isr(void *arg)
{
    (void)arg;
    pwr_control_wake_from_isr();
}

/** Debounce and press state. */
static pwr_button_t s_btn;
/** True after the pin was configured. */
static bool s_ready;

void pwr_button_start(void)
{
    const gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << PWR_PIN_BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, /* The stock firmware also enables the internal pull-up on this pin. */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_ANYEDGE, /* Both edges wake the owner, so a short tap is not missed between its 100 ms wakes. */
    };                    /* Pin setup. */
    esp_err_t err = gpio_config(&cfg); /* Result of the setup. */
    bool held;            /* True when the pin reads pressed at start. */

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "button pin setup failed: %s, the button stays off", esp_err_to_name(err));
        return;
    }
    err = gpio_install_isr_service(0);
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) { /* Already installed is fine. */
        err = gpio_isr_handler_add(PWR_PIN_BUTTON, button_isr, NULL);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "button interrupt not set: %s, the owner samples the button every 100 ms", esp_err_to_name(err));
    }
    held = gpio_get_level(PWR_PIN_BUTTON) == PWR_BUTTON_LEVEL_PRESSED;
    pwr_button_init(&s_btn, held, esp_timer_get_time() / 1000);
    s_ready = true;
    if (held) {
        ESP_LOGI(TAG, "button held at boot, waiting for release");
    }
}

void pwr_button_service(int64_t now_us)
{
    pwr_button_action_t act; /* Action of a finished press. */

    if (!s_ready) {
        return;
    }
    act = pwr_button_step(&s_btn, gpio_get_level(PWR_PIN_BUTTON) == PWR_BUTTON_LEVEL_PRESSED, now_us / 1000);
    switch (act) {
    case PWR_BUTTON_TOGGLE:
        pd_log_event(PD_LOG_INFO, "Button: short press");
        /* Toggles the relay with source BUTTON through the one ordered owner ring. The owner picks the target. */
        (void)pwr_control_command_async(PWR_CMD_RELAY_TOGGLE, PWR_SRC_BUTTON, false, 0, false);
        break;
    case PWR_BUTTON_BIND_HOLD:
        pd_log_event(PD_LOG_INFO, "Button: two-second hold, Touch bind or unbind");
        pwr_control_touch_bind_hold(); /* Linked: local unbind. Else: the bind window. Hello: ignored. */
        break;
    case PWR_BUTTON_HOTSPOT:
        pd_activity();
        pd_net_force_ap();
        pd_log_event(PD_LOG_INFO, "Button: long hold, hotspot opened until restart");
        break;
    case PWR_BUTTON_NONE:
    default:
        break;
    }
}

bool pwr_button_busy(void)
{
    return s_ready && pwr_button_active(&s_btn);
}
