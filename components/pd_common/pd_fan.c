/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Part-cooling fan speed from the PWM line (GPIO input, any-edge interrupt).
 *
 * The fan line carries a 200 Hz PWM signal. The interrupt handler does constant work per edge: it
 * stamps the time, tracks the high time and the period, and stores the duty in percent. The render
 * task reads the value through pd_fan_percent(). A line without an edge for 50 ms or more is steady:
 * 0 percent when low, 100 percent when high. See pd.h "Local fan speed".
 */
#include "pd.h"

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

/** Log tag for this module. */
static const char *TAG = "ps_fan";

/** Time without an edge in microseconds after which the line counts as steady, 50 ms. */
#define PD_FAN_STEADY_US 50000

/** Protects the edge state below. The interrupt handler writes it and pd_fan_percent() reads it. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
/** True after pd_fan_start() armed the interrupt. */
static volatile bool s_started;
/** Line level after the last edge: 1 high, 0 low. Protected by s_mux. */
static int s_level;
/** esp_timer time in microseconds of the last edge. Protected by s_mux. */
static int64_t s_last_edge_us;
/** esp_timer time in microseconds of the last rising edge, 0 when none yet. Protected by s_mux. */
static int64_t s_rise_us;
/** High time in microseconds of the cycle that began at s_rise_us. Valid when s_high_ok is true. Protected by s_mux. */
static int64_t s_high_us;
/** True when s_high_us holds the falling edge of the running cycle. Protected by s_mux. */
static bool s_high_ok;
/** Latest measured duty 0..100, or -1 when no cycle was measured yet. Protected by s_mux. */
static int s_pct = -1;

/** Handles one edge of the fan line. Constant work: no loops, no logging, no blocking calls. */
static void IRAM_ATTR fan_isr(void *arg)
{
    /* The interrupt time in microseconds. */
    int64_t now = esp_timer_get_time();
    /* The line level after this edge. */
    int level = gpio_get_level((gpio_num_t)(intptr_t)arg);

    portENTER_CRITICAL_ISR(&s_mux);
    /* A gap of 50 ms or more ends a steady phase: the old cycle data no longer applies, and the duty continues from the steady value. */
    if (now - s_last_edge_us >= PD_FAN_STEADY_US) {
        s_pct = s_level ? 100 : 0;
        s_rise_us = 0;
        s_high_ok = false;
    }
    if (level) {
        /* Rising edge: the cycle since the previous rising edge is complete. */
        if (s_rise_us != 0 && s_high_ok) {
            /* Period of the completed cycle in microseconds. */
            int64_t period = now - s_rise_us;

            if (period > 0 && period < PD_FAN_STEADY_US && s_high_us <= period) {
                s_pct = (int)((100 * s_high_us + period / 2) / period);
            }
        }
        s_rise_us = now;
        s_high_ok = false;
    } else if (s_rise_us != 0) {
        /* Falling edge: the high time of the running cycle ends here. */
        s_high_us = now - s_rise_us;
        s_high_ok = true;
    }
    s_level = level;
    s_last_edge_us = now;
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
    s_level = gpio_get_level((gpio_num_t)gpio);
    s_last_edge_us = esp_timer_get_time();
    s_rise_us = 0;
    s_high_ok = false;
    s_pct = -1;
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
    /* The current time in microseconds. */
    int64_t now;

    if (!s_started) {
        return -1;
    }
    now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    if (now - s_last_edge_us >= PD_FAN_STEADY_US) {
        /* A steady line: the level is the duty. */
        pct = s_level ? 100 : 0;
    } else {
        pct = s_pct;
    }
    portEXIT_CRITICAL(&s_mux);
    return pct;
}
