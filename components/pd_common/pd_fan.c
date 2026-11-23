/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Part-cooling fan speed from the PWM line (GPIO input, any-edge interrupt).
 *
 * The fan line carries a 200 Hz PWM signal. This module owns the GPIO and the interrupt; the measurement
 * itself is the pure pd_fan_logic.c unit. The interrupt handler stamps the edge into the shared state under
 * s_mux, and the render task reads the duty through pd_fan_percent(). A line without an edge for 50 ms or
 * more is steady: 0 percent when low, 100 percent when high. See pd.h "Local fan speed".
 */
#include "pd.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#include "pd_fan_logic.h"

/** Log tag for this module. */
static const char *TAG = "ps_fan";

/** Protects s_fan. The interrupt handler writes it and pd_fan_percent() reads it. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
/** True after pd_fan_start() armed the interrupt. */
static volatile bool s_started;
/** Edge state of the fan line. Protected by s_mux. */
static pd_fan_state_t s_fan;

/**
 * Handles one edge of the fan line. The ISR service is installed without ESP_INTR_FLAG_IRAM, so this
 * handler and pd_fan_logic.c may run from flash.
 */
static void fan_isr(void *arg)
{
    /* The interrupt time in microseconds. */
    int64_t now = esp_timer_get_time();
    /* The line level after this edge. */
    int level = gpio_get_level((gpio_num_t)(intptr_t)arg);

    portENTER_CRITICAL_ISR(&s_mux);
    pd_fan_edge(&s_fan, level, now);
    portEXIT_CRITICAL_ISR(&s_mux);
}

/** Starts the duty measurement on pd_product()->fan_gpio. */
esp_err_t pd_fan_start(void)
{
    /* The fan GPIO of this product. */
    int gpio = pd_product()->fan_gpio;
    /* Pin setup: input with the internal pull-up and an interrupt on both edges. */
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << (gpio < 0 ? 0 : gpio),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    /* Result of the driver calls. */
    esp_err_t err;

    if (gpio < 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (s_started) {
        return ESP_OK;
    }
    err = gpio_config(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config failed: %s", esp_err_to_name(err));
        return err;
    }
    /* Another module may have installed the shared ISR service already; that is not an error. */
    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "isr service failed: %s", esp_err_to_name(err));
        return err;
    }
    /* The state before the first edge: the current level, stamped now. */
    portENTER_CRITICAL(&s_mux);
    pd_fan_reset(&s_fan, gpio_get_level((gpio_num_t)gpio), esp_timer_get_time());
    portEXIT_CRITICAL(&s_mux);
    err = gpio_isr_handler_add((gpio_num_t)gpio, fan_isr, (void *)(intptr_t)gpio);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "isr handler failed: %s", esp_err_to_name(err));
        return err;
    }
    s_started = true;
    ESP_LOGI(TAG, "fan PWM input on GPIO%d", gpio);
    return ESP_OK;
}

/** Returns the measured fan duty in percent, or -1 when not started or not measured yet. */
int pd_fan_percent(void)
{
    /* Result: 0..100, or -1. */
    int pct;

    if (!s_started) {
        return -1;
    }
    portENTER_CRITICAL(&s_mux);
    pct = pd_fan_read(&s_fan, esp_timer_get_time());
    portEXIT_CRITICAL(&s_mux);
    return pct;
}
