/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Semaphore stubs for the single-threaded owner host build: a take always succeeds, because no other task runs. */
#pragma once
#include "FreeRTOS.h"

typedef struct stub_sem *SemaphoreHandle_t; /**< Fake semaphore. */

SemaphoreHandle_t xSemaphoreCreateMutex(void);
SemaphoreHandle_t xSemaphoreCreateBinary(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks);
BaseType_t xSemaphoreGive(SemaphoreHandle_t sem);
