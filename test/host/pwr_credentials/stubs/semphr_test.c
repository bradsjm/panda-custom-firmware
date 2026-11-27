/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Real mutexes and the take hook of the semphr.h stub: the settings store writes under a real lock, so a test can
// run another writer before a call acquires the writer lock and observe whether the call reads the store again.
#include <stdlib.h>

#include "freertos/semphr.h"

/** Handles of the takes since the last clear, in order. */
SemaphoreHandle_t semphr_test_takes[SEMPHR_TEST_TAKES];
/** Number of recorded takes, capped at SEMPHR_TEST_TAKES. */
unsigned semphr_test_take_count;
/** Take of this handle runs the hook before it acquires the mutex, or NULL for no hook. */
SemaphoreHandle_t semphr_test_before_handle;
/** The hook that a take of semphr_test_before_handle runs. */
void (*semphr_test_before_hook)(void);

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    pthread_mutex_t *m = calloc(1, sizeof(*m)); /* New mutex. */

    if (m == NULL) {
        return NULL;
    }
    if (pthread_mutex_init(m, NULL) != 0) {
        free(m);
        return NULL;
    }
    return m;
}

int xSemaphoreTake(SemaphoreHandle_t h, unsigned t)
{
    (void)t; /* The host lock never times out. */

    if (h == NULL) {
        return pdFALSE;
    }
    if (semphr_test_take_count < SEMPHR_TEST_TAKES) {
        semphr_test_takes[semphr_test_take_count++] = h;
    }
    if (semphr_test_before_handle != NULL && h == semphr_test_before_handle && semphr_test_before_hook != NULL) {
        semphr_test_before_hook();
    }
    return pthread_mutex_lock(h) == 0 ? pdTRUE : pdFALSE;
}

int xSemaphoreGive(SemaphoreHandle_t h)
{
    return h != NULL && pthread_mutex_unlock(h) == 0 ? pdTRUE : pdFALSE;
}
