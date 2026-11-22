/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of the led_strip component. Each strip records the last pixel values it received.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
// Pixels a fake strip can record; the same as PD_LED_MAX.
#define FAKE_LED_MAX 100
// Fake strip: the last red, green, and blue arguments per pixel index.
struct led_strip_t { uint8_t px[FAKE_LED_MAX][3]; };
typedef struct led_strip_t *led_strip_handle_t;
typedef enum { LED_MODEL_WS2812 = 0 } led_model_t;
typedef enum { RMT_CLK_SRC_DEFAULT = 0 } rmt_clock_source_t;
typedef struct { uint32_t format; } led_color_component_format_t;
#define LED_STRIP_COLOR_COMPONENT_FMT_GRB ((led_color_component_format_t){.format = 0})
typedef struct {
    int strip_gpio_num;
    uint32_t max_leds;
    led_model_t led_model;
    led_color_component_format_t color_component_format;
    struct { uint32_t invert_out: 1; } flags;
} led_strip_config_t;
typedef struct {
    rmt_clock_source_t clk_src;
    uint32_t resolution_hz;
    size_t mem_block_symbols;
    struct { uint32_t with_dma: 1; } flags;
} led_strip_rmt_config_t;
esp_err_t led_strip_new_rmt_device(const led_strip_config_t *cfg, const led_strip_rmt_config_t *rmt, led_strip_handle_t *out);
esp_err_t led_strip_del(led_strip_handle_t strip);
esp_err_t led_strip_set_pixel(led_strip_handle_t strip, uint32_t index, uint32_t red, uint32_t green, uint32_t blue);
esp_err_t led_strip_refresh(led_strip_handle_t strip);
esp_err_t led_strip_clear(led_strip_handle_t strip);
