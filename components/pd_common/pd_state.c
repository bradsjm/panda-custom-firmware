/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Shared runtime state: name tables, state version, event log, user activity, delayed restart.
 * Owner: core. Contract: pd.h "Name tables", "Shared runtime state and event log", "System helpers".
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "pd.h"

/** Log tag of this module. */
static const char *TAG = "ps_state";

/** Product descriptor of this build. Set once by pd_product_set() before any other module runs. */
static const pd_product_t *s_product;

/** Number of entries in the event log ring. */
#define PD_LOG_RING 32

void pd_product_set(const pd_product_t *product)
{
    s_product = product;
}

const pd_product_t *pd_product(void)
{
    return s_product;
}

/* ------------------------------------------------------------------------------------------
 * State version, event log, activity
 * ---------------------------------------------------------------------------------------- */

/** Lock for the event log and the activity time. NULL before pd_state_init(). */
static SemaphoreHandle_t s_lock;

/** State version counter. Updated with atomic operations. */
static uint32_t s_version;

/** Event ring storage. Index is (sequence number - 1) modulo PD_LOG_RING. */
static pd_event_t s_ring[PD_LOG_RING];

/** Number of events currently held, 0..PD_LOG_RING. */
static size_t s_ring_count;

/** Sequence number the next event receives. The first event is number 1. */
static uint32_t s_next_seq = 1;

/** esp_timer time of the last user activity in microseconds. Guarded by s_lock. */
static int64_t s_activity_us;

/** One atomic claim covers preparation, an OTA transfer if any, and the delay until reboot. */
static bool s_restart_reserved;

void pd_state_init(void)
{
    if (s_lock != NULL) {
        return;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        ESP_LOGE(TAG, "cannot create the state lock");
        return;
    }
    s_activity_us = esp_timer_get_time();
}

uint32_t pd_state_version(void)
{
    return __atomic_load_n(&s_version, __ATOMIC_RELAXED);
}

void pd_state_touch(void)
{
    __atomic_fetch_add(&s_version, 1, __ATOMIC_RELAXED);
}

void pd_log_event(pd_log_level_t level, const char *fmt, ...)
{
    pd_event_t ev;     /* Event under construction. */
    va_list ap;        /* Variable arguments of the message. */
    uint32_t seq;      /* Sequence number given to this event. */

    memset(&ev, 0, sizeof(ev));
    ev.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    ev.level = level;
    va_start(ap, fmt);
    vsnprintf(ev.msg, sizeof(ev.msg), fmt, ap);
    va_end(ap);

    if (level == PD_LOG_ERROR) {
        ESP_LOGE(TAG, "event: %s", ev.msg);
    } else if (level == PD_LOG_WARN) {
        ESP_LOGW(TAG, "event: %s", ev.msg);
    } else {
        ESP_LOGI(TAG, "event: %s", ev.msg);
    }

    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        seq = s_next_seq++;
        s_ring[(seq - 1) % PD_LOG_RING] = ev;
        if (s_ring_count < PD_LOG_RING) {
            s_ring_count++;
        }
        xSemaphoreGive(s_lock);
    }
    pd_state_touch();
}

size_t pd_log_get(pd_event_t *out, size_t max, uint32_t *seq)
{
    size_t n = 0;       /* Number of events copied. */
    size_t i;           /* Copy index, oldest first. */
    uint32_t first_seq; /* Sequence number of the oldest event to copy. */

    if (seq != NULL) {
        *seq = 0;
    }
    if (out == NULL || max == 0 || s_lock == NULL) {
        return 0;
    }
    if (xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return 0;
    }
    if (seq != NULL) {
        *seq = s_ring_count > 0 ? s_next_seq - 1 : 0;
    }
    n = (s_ring_count < max) ? s_ring_count : max;
    first_seq = s_next_seq - (uint32_t)n;
    for (i = 0; i < n; i++) {
        out[i] = s_ring[(first_seq + i - 1) % PD_LOG_RING];
    }
    xSemaphoreGive(s_lock);
    return n;
}

uint32_t pd_log_seq(void)
{
    uint32_t seq = 0; /* Newest sequence number, 0 when empty. */

    if (s_lock == NULL || xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return 0;
    }
    if (s_ring_count > 0) {
        seq = s_next_seq - 1;
    }
    xSemaphoreGive(s_lock);
    return seq;
}

void pd_log_clear(void)
{
    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        /* The sequence counter keeps running so a later event never reuses a number. */
        s_ring_count = 0;
        xSemaphoreGive(s_lock);
    }
    pd_state_touch();
}

void pd_activity(void)
{
    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        s_activity_us = esp_timer_get_time();
        xSemaphoreGive(s_lock);
    }
    pd_state_touch();
}

int64_t pd_activity_time(void)
{
    int64_t t = 0; /* Last activity time in microseconds. */

    if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
        t = s_activity_us;
        xSemaphoreGive(s_lock);
    }
    return t;
}

/** Timer callback that restarts the chip. */
static void restart_cb(void *arg)
{
    (void)arg;
    ESP_LOGW(TAG, "restarting now");
    esp_restart();
}

bool pd_restart_reserve(void)
{
    return !__atomic_exchange_n(&s_restart_reserved, true, __ATOMIC_SEQ_CST);
}

void pd_restart_cancel(void)
{
    __atomic_store_n(&s_restart_reserved, false, __ATOMIC_SEQ_CST);
}

void pd_restart_later(uint32_t delay_ms)
{
    esp_timer_create_args_t args = {
        .callback = restart_cb,
        .name = "ps_restart",
    };                          /* One-shot timer description. */
    esp_err_t err;              /* Result of the timer calls. */
    esp_timer_handle_t timer;   /* Timer created by this call. */

    err = esp_timer_create(&args, &timer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "restart timer create failed: %s", esp_err_to_name(err));
        esp_restart();
        return;
    }
    err = esp_timer_start_once(timer, (uint64_t)delay_ms * 1000ULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "restart timer start failed: %s", esp_err_to_name(err));
        esp_restart();
    }
}
