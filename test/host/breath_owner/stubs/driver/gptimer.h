/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/** Host stub of driver/gptimer.h: records the alarm callback so the test can invoke it directly. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct gptimer *gptimer_handle_t;

typedef enum {
    GPTIMER_CLK_SRC_DEFAULT = 0
} gptimer_clock_source_t;

typedef enum {
    GPTIMER_COUNT_UP = 0
} gptimer_count_direction_t;

typedef struct {
    uint64_t alarm_count;
    uint64_t reload_count;
    struct {
        int auto_reload_on_alarm;
    } flags;
} gptimer_alarm_config_t;

typedef struct {
    uint32_t dummy;
} gptimer_alarm_event_data_t;

typedef struct {
    bool (*on_alarm)(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *user_ctx);
} gptimer_event_callbacks_t;

typedef struct {
    gptimer_clock_source_t clk_src;
    gptimer_count_direction_t direction;
    uint32_t resolution_hz;
} gptimer_config_t;

esp_err_t gptimer_new_timer(const gptimer_config_t *config, gptimer_handle_t *out);
esp_err_t gptimer_register_event_callbacks(gptimer_handle_t timer, const gptimer_event_callbacks_t *callbacks,
                                           void *user_ctx);
esp_err_t gptimer_set_alarm_action(gptimer_handle_t timer, const gptimer_alarm_config_t *alarm);
esp_err_t gptimer_enable(gptimer_handle_t timer);
esp_err_t gptimer_start(gptimer_handle_t timer);
esp_err_t gptimer_disable(gptimer_handle_t timer);
esp_err_t gptimer_del_timer(gptimer_handle_t timer);
