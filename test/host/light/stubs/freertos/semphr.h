/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of semphr.h. Mutexes are no-ops: the host tests run on one thread.
#pragma once
#include "FreeRTOS.h"
typedef void *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (SemaphoreHandle_t)1; }
static inline int xSemaphoreTake(SemaphoreHandle_t h, unsigned t) { (void)h; (void)t; return pdTRUE; }
static inline int xSemaphoreGive(SemaphoreHandle_t h) { (void)h; return pdTRUE; }
static inline void vSemaphoreDelete(SemaphoreHandle_t h) { (void)h; }
