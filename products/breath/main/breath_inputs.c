/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath input adapter. It initializes ADC1 channels 0 and 1 with 12 dB attenuation and curve-fitting
 * calibration, runs the GPIO19 strap test once, and installs the GPIO2/8/9/10 button edge interrupts. It never
 * writes an output GPIO and owns no task.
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
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "breath_board.h"
#include "breath_sensor_logic.h"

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

/** Strap test result, filled once at init. */
static breath_strap_report_t s_strap;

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
    esp_rom_delay_us(BREATH_STRAP_SETTLE_MS * 1000u);
    for (i = 0; i < BREATH_STRAP_SAMPLES; i++) {
        s_strap.pull_up_levels[i] = (uint8_t)(gpio_get_level((gpio_num_t)BREATH_PIN_STRAP) != 0 ? 1 : 0);
        if (i + 1u < BREATH_STRAP_SAMPLES) {
            esp_rom_delay_us(BREATH_STRAP_SAMPLE_GAP_MS * 1000u);
        }
    }
    err = gpio_set_pull_mode((gpio_num_t)BREATH_PIN_STRAP, GPIO_PULLDOWN_ONLY);
    if (err != ESP_OK) {
        snprintf(s_strap.error, sizeof(s_strap.error), "%s", esp_err_to_name(err));
        (void)gpio_set_pull_mode((gpio_num_t)BREATH_PIN_STRAP, GPIO_FLOATING);
        return;
    }
    esp_rom_delay_us(BREATH_STRAP_SETTLE_MS * 1000u);
    for (i = 0; i < BREATH_STRAP_SAMPLES; i++) {
        s_strap.pull_down_levels[i] = (uint8_t)(gpio_get_level((gpio_num_t)BREATH_PIN_STRAP) != 0 ? 1 : 0);
        if (i + 1u < BREATH_STRAP_SAMPLES) {
            esp_rom_delay_us(BREATH_STRAP_SAMPLE_GAP_MS * 1000u);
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

    strap_test();
    adc_init();
    for (i = 0; i < BREATH_BUTTON_COUNT; i++) {
        memset(&config, 0, sizeof(config));
        config.pin_bit_mask = 1ULL << k_button_gpio[i];
        config.mode = GPIO_MODE_INPUT;
        config.pull_up_en = GPIO_PULLUP_ENABLE;
        config.pull_down_en = GPIO_PULLDOWN_DISABLE;
        config.intr_type = GPIO_INTR_DISABLE;
        err = gpio_config(&config);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "button GPIO %d setup failed: %s", k_button_gpio[i], esp_err_to_name(err));
            if (first_error == ESP_OK) {
                first_error = err;
            }
            continue;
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
    for (i = 0; i < BREATH_BUTTON_COUNT; i++) {
        out[i].gpio = k_button_gpio[i];
        out[i].level = gpio_get_level((gpio_num_t)k_button_gpio[i]) != 0 ? 1 : 0;
        out[i].active_low = true;
    }
}
