/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath input adapter. It initializes ADC1 channels 0 and 1 with 12 dB attenuation and curve-fitting
 * calibration, runs the GPIO19 strap test once, and installs the GPIO7 zero-cross and GPIO2/8/9/10 button edge
 * interrupts. It never writes an output GPIO and owns no task.
 * Owner: Breath product. Contract: contract.md sections 6.4 and 7.1.
 */
#include "breath_inputs.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "breath_board.h"
#include "breath_probe_logic.h"

/** Log tag of the input adapter. */
static const char *TAG = "breath_in";

/** Button GPIOs in report order: Dry, Auto, Power, On. */
static const int k_button_gpio[BREATH_BUTTON_COUNT] = {
    BREATH_PIN_BUTTON_DRY,
    BREATH_PIN_BUTTON_AUTO,
    BREATH_PIN_BUTTON_POWER,
    BREATH_PIN_BUTTON_ON,
};

/** ADC1 oneshot unit handle, NULL after a failed initialization. */
static adc_oneshot_unit_handle_t s_adc;
/** Curve-fitting calibration handles per channel. */
static adc_cali_handle_t s_cali[BREATH_ADC_CHANNEL_COUNT];
/** True when the calibration handle of a channel exists. */
static bool s_cali_ok[BREATH_ADC_CHANNEL_COUNT];

/** Zero-cross accumulator. */
static breath_zc_accum_t s_zero_cross;
/** Lock of the zero-cross accumulator. */
static portMUX_TYPE s_zero_cross_lock = portMUX_INITIALIZER_UNLOCKED;

/** Button edge counters. */
static struct {
    uint32_t rising[BREATH_BUTTON_COUNT];     /**< Rising-edge counts, saturated. */
    uint32_t falling[BREATH_BUTTON_COUNT];    /**< Falling-edge counts, saturated. */
    bool overflow[BREATH_BUTTON_COUNT];       /**< A counter saturated. */
    bool have_last[BREATH_BUTTON_COUNT];      /**< A last-edge time exists. */
    uint64_t last_us[BREATH_BUTTON_COUNT];    /**< Last-edge time. */
    int previous[BREATH_BUTTON_COUNT];        /**< Level before the last edge. */
} s_buttons;
/** Lock of the button edge counters. */
static portMUX_TYPE s_buttons_lock = portMUX_INITIALIZER_UNLOCKED;

/** Strap test result, filled once at init. */
static breath_strap_report_t s_strap;

/** Returns the button index of a GPIO, or -1. */
static int button_index(int gpio)
{
    int i; /* Button index. */

    for (i = 0; i < BREATH_BUTTON_COUNT; i++) {
        if (k_button_gpio[i] == gpio) {
            return i;
        }
    }
    return -1;
}

/** Increments a saturated counter and reports saturation. */
static bool sat_increment(uint32_t *value)
{
    if (*value == UINT32_MAX) {
        return true;
    }
    (*value)++;
    return false;
}

/** GPIO interrupt handler of the zero-cross input. */
static void zero_cross_isr(void *arg)
{
    (void)arg;
    portENTER_CRITICAL_ISR(&s_zero_cross_lock);
    breath_zc_feed(&s_zero_cross, (uint64_t)esp_timer_get_time());
    portEXIT_CRITICAL_ISR(&s_zero_cross_lock);
}

/** GPIO interrupt handler of one button. arg is the GPIO number. */
static void button_isr(void *arg)
{
    int gpio = (int)(intptr_t)arg; /* Button GPIO. */
    int index = button_index(gpio); /* Index in the report. */
    int level;                      /* Level after the edge. */

    if (index < 0) {
        return;
    }
    level = gpio_get_level((gpio_num_t)gpio);
    portENTER_CRITICAL_ISR(&s_buttons_lock);
    s_buttons.previous[index] = level;
    if (level != 0) {
        s_buttons.overflow[index] |= sat_increment(&s_buttons.rising[index]);
    } else {
        s_buttons.overflow[index] |= sat_increment(&s_buttons.falling[index]);
    }
    s_buttons.last_us[index] = (uint64_t)esp_timer_get_time();
    s_buttons.have_last[index] = true;
    portEXIT_CRITICAL_ISR(&s_buttons_lock);
}

/** Runs the 2 ms settle and the three-sample pull-up and pull-down test of GPIO19. */
static void strap_test(void)
{
    gpio_config_t config = {
        .pin_bit_mask = 1ULL << BREATH_PIN_STRAP,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    }; /* Plain input without pull. */
    esp_err_t err; /* Result of the GPIO calls. */
    unsigned i;    /* Sample index. */

    memset(&s_strap, 0, sizeof(s_strap));
    s_strap.classification = BREATH_STRAP_UNSTABLE;
    err = gpio_config(&config);
    if (err != ESP_OK) {
        snprintf(s_strap.error, sizeof(s_strap.error), "%s", esp_err_to_name(err));
        return;
    }
    err = gpio_set_pull_mode((gpio_num_t)BREATH_PIN_STRAP, GPIO_PULLUP_ONLY);
    if (err != ESP_OK) {
        snprintf(s_strap.error, sizeof(s_strap.error), "%s", esp_err_to_name(err));
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(BREATH_STRAP_SETTLE_MS));
    for (i = 0; i < BREATH_STRAP_SAMPLES; i++) {
        s_strap.pull_up_levels[i] = (uint8_t)(gpio_get_level((gpio_num_t)BREATH_PIN_STRAP) != 0 ? 1 : 0);
        if (i + 1u < BREATH_STRAP_SAMPLES) {
            vTaskDelay(pdMS_TO_TICKS(BREATH_STRAP_SAMPLE_GAP_MS));
        }
    }
    err = gpio_set_pull_mode((gpio_num_t)BREATH_PIN_STRAP, GPIO_PULLDOWN_ONLY);
    if (err != ESP_OK) {
        snprintf(s_strap.error, sizeof(s_strap.error), "%s", esp_err_to_name(err));
        (void)gpio_set_pull_mode((gpio_num_t)BREATH_PIN_STRAP, GPIO_FLOATING);
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(BREATH_STRAP_SETTLE_MS));
    for (i = 0; i < BREATH_STRAP_SAMPLES; i++) {
        s_strap.pull_down_levels[i] = (uint8_t)(gpio_get_level((gpio_num_t)BREATH_PIN_STRAP) != 0 ? 1 : 0);
        if (i + 1u < BREATH_STRAP_SAMPLES) {
            vTaskDelay(pdMS_TO_TICKS(BREATH_STRAP_SAMPLE_GAP_MS));
        }
    }
    (void)gpio_set_pull_mode((gpio_num_t)BREATH_PIN_STRAP, GPIO_FLOATING);
    s_strap.classification = breath_strap_classify(s_strap.pull_up_levels, s_strap.pull_down_levels);
    if (s_strap.classification == BREATH_STRAP_LOW) {
        s_strap.have_reference = true;
        s_strap.inferred_reference_ohm = BREATH_NTC_REF_LOW_OHM;
    } else if (s_strap.classification == BREATH_STRAP_HIGH) {
        s_strap.have_reference = true;
        s_strap.inferred_reference_ohm = BREATH_NTC_REF_HIGH_OHM;
    }
}

/** Initializes both ADC channels and their curve-fitting calibration. */
static void adc_init(void)
{
    const adc_oneshot_unit_init_cfg_t unit_config = {
        .unit_id = ADC_UNIT_1,
    }; /* ADC1 oneshot unit. */
    const adc_oneshot_chan_cfg_t channel_config = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    }; /* Both channels use the stock 12 dB, 12-bit configuration. */
    static const adc_channel_t k_channels[BREATH_ADC_CHANNEL_COUNT] = {ADC_CHANNEL_0, ADC_CHANNEL_1}; /* ADC1 ch0, ch1. */
    esp_err_t err; /* Result of the ADC calls. */
    unsigned i;    /* Channel index. */

    err = adc_oneshot_new_unit(&unit_config, &s_adc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ADC1 unit setup failed: %s", esp_err_to_name(err));
        s_adc = NULL;
        return;
    }
    for (i = 0; i < BREATH_ADC_CHANNEL_COUNT; i++) {
        err = adc_oneshot_config_channel(s_adc, k_channels[i], &channel_config);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ADC1 channel %u setup failed: %s", i, esp_err_to_name(err));
        }
        {
            const adc_cali_curve_fitting_config_t cali_config = {
                .unit_id = ADC_UNIT_1,
                .chan = k_channels[i],
                .atten = ADC_ATTEN_DB_12,
                .bitwidth = ADC_BITWIDTH_12,
            }; /* Curve-fitting calibration of this channel. */

            err = adc_cali_create_scheme_curve_fitting(&cali_config, &s_cali[i]);
            if (err == ESP_OK) {
                s_cali_ok[i] = true;
            } else {
                ESP_LOGE(TAG, "ADC1 calibration %u unavailable: %s", i, esp_err_to_name(err));
                s_cali[i] = NULL;
                s_cali_ok[i] = false;
            }
        }
    }
}

esp_err_t breath_inputs_init(void)
{
    gpio_config_t config; /* Input configuration under construction. */
    esp_err_t first_error = ESP_OK; /* First failure that the caller should see. */
    esp_err_t err;        /* Result of one call. */
    unsigned i;           /* Button index. */

    breath_zc_init(&s_zero_cross);
    strap_test();
    adc_init();
    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "GPIO ISR service failed: %s", esp_err_to_name(err));
        first_error = err;
    }
    memset(&config, 0, sizeof(config));
    config.pin_bit_mask = 1ULL << BREATH_PIN_ZERO_CROSS;
    config.mode = GPIO_MODE_INPUT;
    config.pull_up_en = GPIO_PULLUP_ENABLE;
    config.pull_down_en = GPIO_PULLDOWN_DISABLE;
    config.intr_type = GPIO_INTR_POSEDGE;
    err = gpio_config(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "zero-cross pin setup failed: %s", esp_err_to_name(err));
        if (first_error == ESP_OK) {
            first_error = err;
        }
    } else {
        err = gpio_isr_handler_add((gpio_num_t)BREATH_PIN_ZERO_CROSS, zero_cross_isr, NULL);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "zero-cross ISR setup failed: %s", esp_err_to_name(err));
            if (first_error == ESP_OK) {
                first_error = err;
            }
        }
    }
    for (i = 0; i < BREATH_BUTTON_COUNT; i++) {
        memset(&config, 0, sizeof(config));
        config.pin_bit_mask = 1ULL << k_button_gpio[i];
        config.mode = GPIO_MODE_INPUT;
        config.pull_up_en = GPIO_PULLUP_ENABLE;
        config.pull_down_en = GPIO_PULLDOWN_DISABLE;
        config.intr_type = GPIO_INTR_ANYEDGE;
        err = gpio_config(&config);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "button GPIO %d setup failed: %s", k_button_gpio[i], esp_err_to_name(err));
            if (first_error == ESP_OK) {
                first_error = err;
            }
            continue;
        }
        s_buttons.previous[i] = gpio_get_level((gpio_num_t)k_button_gpio[i]);
        err = gpio_isr_handler_add((gpio_num_t)k_button_gpio[i], button_isr, (void *)(intptr_t)k_button_gpio[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "button GPIO %d ISR setup failed: %s", k_button_gpio[i], esp_err_to_name(err));
            if (first_error == ESP_OK) {
                first_error = err;
            }
        }
    }
    return first_error;
}

void breath_inputs_sample(uint64_t now_us, breath_inputs_t *out)
{
    static const adc_channel_t k_channels[BREATH_ADC_CHANNEL_COUNT] = {ADC_CHANNEL_0, ADC_CHANNEL_1}; /* ADC1 ch0, ch1. */
    unsigned i; /* Channel index. */

    if (out == NULL) {
        return;
    }
    memset(out->adc, 0, sizeof(out->adc));
    memset(out->ntc, 0, sizeof(out->ntc));
    for (i = 0; i < BREATH_ADC_CHANNEL_COUNT; i++) {
        breath_adc_input_t *input = &out->adc[i]; /* Channel under construction. */
        bool raw_ok = false;                      /* Raw read succeeded. */
        bool mv_ok = false;                       /* Calibration conversion succeeded. */
        int raw = 0;                              /* Raw sample. */
        int mv = 0;                               /* Calibrated millivolts. */

        input->channel = (uint8_t)i;
        input->gpio = (uint8_t)i;
        input->sample_us = now_us;
        input->calibration_ok = s_cali_ok[i];
        input->reference_ohm = s_strap.have_reference ? s_strap.inferred_reference_ohm : 0u;
        if (s_adc != NULL) {
            if (adc_oneshot_read(s_adc, k_channels[i], &raw) == ESP_OK) {
                raw_ok = true;
                input->raw_valid = true;
                input->raw = (uint16_t)raw;
            }
            if (raw_ok && input->calibration_ok) {
                if (adc_cali_raw_to_voltage(s_cali[i], raw, &mv) == ESP_OK) {
                    mv_ok = true;
                    input->mv_valid = true;
                    input->mv = (uint32_t)mv;
                }
            }
        }
        /* A missing calibration is reported as calibration_error, not as a read error. */
        input->read_ok = raw_ok && (input->calibration_ok ? mv_ok : true);
        breath_ntc_convert(input, &out->ntc[i]);
    }
    out->sample_us = now_us;
    out->have_sample = true;
}

void breath_inputs_strap(breath_strap_report_t *out)
{
    if (out != NULL) {
        *out = s_strap;
    }
}

void breath_inputs_buttons(breath_button_report_t out[BREATH_BUTTON_COUNT])
{
    unsigned i; /* Button index. */

    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(breath_button_report_t) * BREATH_BUTTON_COUNT);
    portENTER_CRITICAL(&s_buttons_lock);
    for (i = 0; i < BREATH_BUTTON_COUNT; i++) {
        out[i].gpio = k_button_gpio[i];
        out[i].level = s_buttons.previous[i] != 0 ? 1 : 0;
        out[i].active_low = true;
        out[i].rising_edges = s_buttons.rising[i];
        out[i].falling_edges = s_buttons.falling[i];
        out[i].counter_overflow = s_buttons.overflow[i];
        out[i].have_last_edge = s_buttons.have_last[i];
        out[i].last_edge_us = s_buttons.last_us[i];
    }
    portEXIT_CRITICAL(&s_buttons_lock);
}

void breath_inputs_zero_cross(uint64_t now_us, breath_zc_snapshot_t *out)
{
    if (out == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_zero_cross_lock);
    breath_zc_snapshot(&s_zero_cross, now_us, out);
    portEXIT_CRITICAL(&s_zero_cross_lock);
}
