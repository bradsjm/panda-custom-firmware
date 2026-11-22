/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host test stub of semphr.h. Mutexes are no-ops: the printer test runs on one thread. */
#pragma once
#include "FreeRTOS.h"

/** Mutex handle type. */
typedef void *SemaphoreHandle_t;

/** Creates a dummy mutex handle. */
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { return (SemaphoreHandle_t)1; }
/** Takes the dummy mutex. */
static inline int xSemaphoreTake(SemaphoreHandle_t h, unsigned t) { (void)h; (void)t; return pdTRUE; }
/** Gives the dummy mutex. */
static inline int xSemaphoreGive(SemaphoreHandle_t h) { (void)h; return pdTRUE; }
