/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/** Host implementations of the GPIO, GPTimer, esp_timer, and register calls of the real-apply suite. */
#include <string.h>

#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "esp_timer.h"
#include "soc/gpio_reg.h"
#include "soc/io_mux_reg.h"

int fake_gpio_levels[FAKE_GPIO_PINS];
int fake_gpio_fail_pin = -1;
int fake_gpio_fail_writes;
int fake_gpio_log_pin[FAKE_GPIO_LOG_MAX];
int fake_gpio_log_level[FAKE_GPIO_LOG_MAX];
int fake_gpio_log_n;
int64_t fake_esp_time_us;

static uint32_t s_reg_in;
static uint32_t s_reg_iomux;
static uint32_t s_reg_out_w1tc;
static gptimer_event_callbacks_t s_callbacks;
static int s_timer_object;

esp_err_t gpio_set_level(gpio_num_t pin, int level)
{
    if (pin < 0 || pin >= FAKE_GPIO_PINS) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pin == fake_gpio_fail_pin && fake_gpio_fail_writes > 0) {
        fake_gpio_fail_writes--;
        return ESP_FAIL;
    }
    fake_gpio_levels[pin] = level != 0 ? 1 : 0;
    if (fake_gpio_log_n < FAKE_GPIO_LOG_MAX) {
        fake_gpio_log_pin[fake_gpio_log_n] = pin;
        fake_gpio_log_level[fake_gpio_log_n] = level != 0 ? 1 : 0;
        fake_gpio_log_n++;
    }
    return ESP_OK;
}

int gpio_get_level(gpio_num_t pin)
{
    if (pin < 0 || pin >= FAKE_GPIO_PINS) {
        return 0;
    }
    return fake_gpio_levels[pin];
}

esp_err_t gpio_config(const gpio_config_t *config)
{
    return config != NULL ? ESP_OK : ESP_ERR_INVALID_ARG;
}

int fake_gpio_first(int pin, int level)
{
    int i; /* Log index. */

    for (i = 0; i < fake_gpio_log_n; i++) {
        if (fake_gpio_log_pin[i] == pin && fake_gpio_log_level[i] == level) {
            return i;
        }
    }
    return -1;
}

int fake_gpio_first_from(int mark, int pin, int level)
{
    int i; /* Log index. */

    for (i = mark < 0 ? 0 : mark; i < fake_gpio_log_n; i++) {
        if (fake_gpio_log_pin[i] == pin && fake_gpio_log_level[i] == level) {
            return i;
        }
    }
    return -1;
}

int fake_gpio_last(int pin, int level)
{
    int i; /* Log index. */

    for (i = fake_gpio_log_n - 1; i >= 0; i--) {
        if (fake_gpio_log_pin[i] == pin && fake_gpio_log_level[i] == level) {
            return i;
        }
    }
    return -1;
}

void fake_gpio_reset(void)
{
    memset(fake_gpio_levels, 0, sizeof(fake_gpio_levels));
    memset(fake_gpio_log_pin, 0, sizeof(fake_gpio_log_pin));
    memset(fake_gpio_log_level, 0, sizeof(fake_gpio_log_level));
    fake_gpio_log_n = 0;
    fake_gpio_fail_pin = -1;
    fake_gpio_fail_writes = 0;
}

esp_err_t gptimer_new_timer(const gptimer_config_t *config, gptimer_handle_t *out)
{
    (void)config;
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (gptimer_handle_t)&s_timer_object;
    return ESP_OK;
}

esp_err_t gptimer_register_event_callbacks(gptimer_handle_t timer, const gptimer_event_callbacks_t *callbacks,
                                           void *user_ctx)
{
    (void)timer;
    (void)user_ctx;
    if (callbacks != NULL) {
        s_callbacks = *callbacks;
    }
    return ESP_OK;
}

esp_err_t gptimer_set_alarm_action(gptimer_handle_t timer, const gptimer_alarm_config_t *alarm)
{
    (void)timer;
    (void)alarm;
    return ESP_OK;
}

esp_err_t gptimer_enable(gptimer_handle_t timer)
{
    (void)timer;
    return ESP_OK;
}

esp_err_t gptimer_start(gptimer_handle_t timer)
{
    (void)timer;
    return ESP_OK;
}

esp_err_t gptimer_disable(gptimer_handle_t timer)
{
    (void)timer;
    return ESP_OK;
}

esp_err_t gptimer_del_timer(gptimer_handle_t timer)
{
    (void)timer;
    return ESP_OK;
}

int64_t esp_timer_get_time(void)
{
    return fake_esp_time_us;
}

uint32_t fake_reg_read(uint32_t reg)
{
    switch (reg) {
    case GPIO_IN_REG:
        return s_reg_in;
    case IO_MUX_GPIO18_REG:
        return s_reg_iomux;
    default:
        return 0u;
    }
}

void fake_reg_write(uint32_t reg, uint32_t value)
{
    if (reg == GPIO_OUT_W1TC_REG) {
        s_reg_out_w1tc |= value;
    }
}

void fake_reg_set_bit(uint32_t reg, uint32_t bit)
{
    if (reg == IO_MUX_GPIO18_REG) {
        s_reg_iomux |= bit;
    }
}
