/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of esp_timer.h: the meter driver reads this clock for its cycle and retry times.
#pragma once

#include <stdint.h>

int64_t esp_timer_get_time(void);

/** Monotonic time in microseconds that the stub returns. */
extern int64_t fake_meter_now_us;
