/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of semphr.h with real mutexes, so a test can insert another settings writer before a call takes the
// writer lock. Every other mutex user in this suite is single-threaded and only takes and gives the lock.
#pragma once
#include <pthread.h>
#include <stddef.h>

#include "freertos/FreeRTOS.h"

/** Number of take events that the shim records. */
#define SEMPHR_TEST_TAKES 16

/** Mutex handle of this shim. */
typedef pthread_mutex_t *SemaphoreHandle_t;

/** Handles of the takes since the last clear, in order. */
extern SemaphoreHandle_t semphr_test_takes[SEMPHR_TEST_TAKES];
/** Number of recorded takes, capped at SEMPHR_TEST_TAKES. */
extern unsigned semphr_test_take_count;
/** Take of this handle runs the hook before it acquires the mutex, or NULL for no hook. */
extern SemaphoreHandle_t semphr_test_before_handle;
/** The hook that a take of semphr_test_before_handle runs. */
extern void (*semphr_test_before_hook)(void);

SemaphoreHandle_t xSemaphoreCreateMutex(void);
int xSemaphoreTake(SemaphoreHandle_t h, unsigned t);
int xSemaphoreGive(SemaphoreHandle_t h);
