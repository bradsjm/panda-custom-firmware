/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host stub of esp_timer.h. The clock is fixed so every document stays byte-identical. */
#pragma once

#include <stdint.h>

/** Returns the fixed fake time in microseconds. */
int64_t esp_timer_get_time(void);
