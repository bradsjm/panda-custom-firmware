/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/** Host stub of esp_timer.h: a settable monotonic microsecond clock. */
#pragma once
#include <stdint.h>

int64_t esp_timer_get_time(void);

/* Test controls. */
extern int64_t fake_esp_time_us;
