/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of task.h. No task runs: the tests call the render steps directly.
#pragma once
#include <stdint.h>
#include "FreeRTOS.h"
typedef void *TaskHandle_t;
typedef uint32_t TickType_t;
typedef void (*TaskFunction_t)(void *arg);
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
static inline TickType_t xTaskGetTickCount(void) { return 0; }
static inline void vTaskDelayUntil(TickType_t *last, TickType_t inc) { *last += inc; }
static inline int xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, unsigned prio, TaskHandle_t *h) {
    (void)fn; (void)name; (void)stack; (void)arg; (void)prio;
    *h = (TaskHandle_t)1;
    return pdPASS;
}
