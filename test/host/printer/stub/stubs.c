/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host implementations of the FreeRTOS, ESP-IDF, and printer glue that pd_printer.c calls. */
#include <setjmp.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "pd.h"
#include "pd_bambu_parse.h"
#include "pd_relay.h"
#include "pd_ssdp.h"
#include "test_hooks.h"

/* Captured printer task function, or NULL. */
static void (*s_task_fn)(void *);
/* Tick waits left before the captured task returns to the test. */
static int s_ticks_left;
/* Jump target that ends one housekeeping tick. */
static jmp_buf s_tick_jmp;
/* Settings that pd_settings_get returns. */
static pd_settings_t s_settings;
/* Event log lines written so far. */
static int s_log_lines;
/* Enabled flag of the last pd_bambu_apply() call. */
static bool s_bambu_enabled;

bool test_bambu_enabled(void)
{
    return s_bambu_enabled;
}

/* Flag of the last pd_ddp_apply() call. */
static bool s_ddp_on;

bool test_ddp_on(void)
{
    return s_ddp_on;
}

void pd_ddp_apply(bool on)
{
    s_ddp_on = on;
}

/** Fake monotonic clock in microseconds; only test_clock_set moves it. */
static int64_t s_now_us;

void test_clock_set(int64_t now_us)
{
    s_now_us = now_us;
}

int64_t esp_timer_get_time(void)
{
    return s_now_us;
}

int test_log_count(void)
{
    return s_log_lines;
}

void test_settings_set(const pd_settings_t *s)
{
    s_settings = *s;
}

void pd_settings_get(pd_settings_t *out)
{
    *out = s_settings;
}

void pd_state_touch(void)
{
}

void pd_log_event(pd_log_level_t level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
    s_log_lines++;
}

int xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg, unsigned prio, TaskHandle_t *out)
{
    (void)name;
    (void)stack;
    (void)arg;
    (void)prio;
    s_task_fn = fn;
    if (out != NULL) {
        *out = (TaskHandle_t)1;
    }
    return pdPASS;
}

uint32_t ulTaskNotifyTake(int clear, uint32_t ticks)
{
    (void)clear;
    (void)ticks;
    if (s_ticks_left <= 0) {
        longjmp(s_tick_jmp, 1);
    }
    s_ticks_left--;
    return 0;
}

void xTaskNotifyGive(TaskHandle_t task)
{
    (void)task;
}

void test_printer_ticks(int n)
{
    if (s_task_fn == NULL) {
        return;
    }
    s_ticks_left = n;
    if (setjmp(s_tick_jmp) == 0) {
        s_task_fn(NULL);
    }
}

esp_err_t pd_bambu_start(void)
{
    return ESP_OK;
}

void pd_bambu_apply(bool enabled, const char *ip, const char *serial, const char *code, bool retry)
{
    s_bambu_enabled = enabled;
    (void)ip;
    (void)serial;
    (void)code;
    (void)retry;
}

void pd_bambu_reconnect(void)
{
}

esp_err_t pd_bambu_request_full(void)
{
    return ESP_OK;
}

uint32_t pd_bambu_full_wait_s(void)
{
    return 0;
}

esp_err_t pd_ssdp_start(void)
{
    return ESP_OK;
}

esp_err_t pd_relay_start(void)
{
    return ESP_OK;
}

void pd_relay_apply(bool bound, const char *serial, bool retry)
{
    (void)bound;
    (void)serial;
    (void)retry;
}

esp_err_t pd_relay_request_full(void)
{
    return ESP_OK;
}

esp_err_t pd_ssdp_scan_start(void)
{
    return ESP_OK;
}

size_t pd_ssdp_scan_results(pd_found_printer_t *out, size_t max, bool *busy)
{
    (void)out;
    (void)max;
    if (busy != NULL) {
        *busy = false;
    }
    return 0;
}
