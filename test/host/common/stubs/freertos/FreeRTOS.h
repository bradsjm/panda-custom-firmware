/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of FreeRTOS.h.
#pragma once
#include <stdint.h>
typedef uint32_t TickType_t; // FreeRTOS tick count type of the production build.
#define pdTRUE 1
#define pdFALSE 0
#define portMAX_DELAY 0xffffffffu
