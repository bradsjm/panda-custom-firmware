/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of esp_timer.h: the monotonic microsecond clock that the deferred-flush schedule reads.
#pragma once
#include <stdint.h>

int64_t esp_timer_get_time(void);
