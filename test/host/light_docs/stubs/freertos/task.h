/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host test stub of task.h. The captured task runs only when the test asks for a tick. */
#pragma once
#include <stdint.h>
#include "FreeRTOS.h"

/** Captures the task function instead of starting a real task. */
int xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg, unsigned prio, TaskHandle_t *out);
/** Returns at once while tick waits remain, else returns to the test. */
uint32_t ulTaskNotifyTake(int clear, uint32_t ticks);
/** Does nothing: the stub task is not notified. */
void xTaskNotifyGive(TaskHandle_t task);
