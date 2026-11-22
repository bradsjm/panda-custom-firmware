/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host test stub of esp_timer.h. The clock is fake and stays at zero. */
#pragma once
#include <stdint.h>

/** Returns the fake monotonic time in microseconds. */
int64_t esp_timer_get_time(void);
