/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/** Host stub of driver/gpio.h: per-pin levels, an ordered write log, and one-pin failure injection. */
#pragma once
#include "esp_err.h"

typedef int gpio_num_t;

typedef enum {
    GPIO_MODE_OUTPUT = 2
} gpio_mode_t;

typedef enum {
    GPIO_PULLUP_DISABLE = 0
} gpio_pullup_t;

typedef enum {
    GPIO_PULLDOWN_DISABLE = 0
} gpio_pulldown_t;

typedef enum {
    GPIO_INTR_DISABLE = 0
} gpio_int_type_t;

typedef struct {
    unsigned long long pin_bit_mask;
    gpio_mode_t mode;
    gpio_pullup_t pull_up_en;
    gpio_pulldown_t pull_down_en;
    gpio_int_type_t intr_type;
} gpio_config_t;

esp_err_t gpio_set_level(gpio_num_t pin, int level);
int gpio_get_level(gpio_num_t pin);
esp_err_t gpio_config(const gpio_config_t *config);

/* Test controls. */
#define FAKE_GPIO_PINS 32
#define FAKE_GPIO_LOG_MAX 512
extern int fake_gpio_levels[FAKE_GPIO_PINS]; /* Last written level of each pin. */
extern int fake_gpio_fail_pin;               /* Pin whose writes fail, -1 for none. */
extern int fake_gpio_fail_writes;            /* Failures left for fake_gpio_fail_pin. */
extern int fake_gpio_log_pin[FAKE_GPIO_LOG_MAX];
extern int fake_gpio_log_level[FAKE_GPIO_LOG_MAX];
extern int fake_gpio_log_n;
/** Returns the index of the first write of pin at level, or -1. */
int fake_gpio_first(int pin, int level);
/** Returns the index of the first write of pin at level at or after mark, or -1. */
int fake_gpio_first_from(int mark, int pin, int level);
/** Returns the index of the last write of pin at level, or -1. */
int fake_gpio_last(int pin, int level);
/** Clears the levels, the log, and the failure injection. */
void fake_gpio_reset(void);
