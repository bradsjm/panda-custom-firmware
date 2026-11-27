/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Task stubs for the single-threaded owner host build. xTaskCreate remembers the entry point and does not run it; the
 * test runs the owner phases itself, so every decision under test is deterministic. */
#pragma once
#include "FreeRTOS.h"

typedef void *TaskHandle_t; /**< Fake task handle. */

BaseType_t xTaskCreate(void (*entry)(void *), const char *name, uint32_t stack, void *arg, unsigned prio,
                       TaskHandle_t *out);
void vTaskDelete(TaskHandle_t task);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task);
uint32_t ulTaskNotifyTake(BaseType_t clear_on_exit, TickType_t ticks);
void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *higher_prio_woken);
void xTaskNotifyGive(TaskHandle_t task);
void vTaskDelay(TickType_t ticks);
