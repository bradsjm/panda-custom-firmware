/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Controllable monotonic clock of the owner host build. It advances only when a test or a simulated event-group wait
 * moves it, so every deadline is asserted to the microsecond. */
#pragma once
#include <stdint.h>

int64_t esp_timer_get_time(void);
