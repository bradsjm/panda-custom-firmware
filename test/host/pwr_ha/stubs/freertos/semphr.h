/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of semphr.h. The host test runs on one thread, so every take and give succeeds.
#pragma once
#include "freertos/FreeRTOS.h"

/** Mutex handle. */
typedef void *SemaphoreHandle_t;

SemaphoreHandle_t xSemaphoreCreateMutex(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t handle, TickType_t wait);
BaseType_t xSemaphoreGive(SemaphoreHandle_t handle);
void vSemaphoreDelete(SemaphoreHandle_t handle);
