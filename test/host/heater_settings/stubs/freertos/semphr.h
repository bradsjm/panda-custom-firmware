/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of semphr.h. Mutexes are counting flags implemented in stubs.c: a zero-wait take fails while the
// mutex is held, so a test can hold the settings writer lock and observe the no-wait path. The host tests run on
// one thread, so a nonzero wait on a mutex that this thread holds models the eventual acquire without blocking.
#pragma once
#include "FreeRTOS.h"
typedef void *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateMutex(void);
int xSemaphoreTake(SemaphoreHandle_t h, unsigned t);
int xSemaphoreGive(SemaphoreHandle_t h);
void stub_mutex_reset(void); // Releases every handle of the previous init, as a restart does.
