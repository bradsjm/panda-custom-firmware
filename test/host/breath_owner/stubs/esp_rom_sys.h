/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of esp_rom_sys.h: the short settle delay does nothing.
#pragma once
#include <stdint.h>
static inline void esp_rom_delay_us(uint32_t us) { (void)us; }
