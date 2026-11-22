/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of esp_timer.h. fake_now_us is the clock that the adapter test sets.
#pragma once
#include <stdint.h>

int64_t esp_timer_get_time(void);

/** Monotonic time in microseconds that esp_timer_get_time() returns. */
extern int64_t fake_now_us;
