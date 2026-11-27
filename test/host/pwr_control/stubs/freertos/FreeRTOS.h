/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Minimal FreeRTOS types for the host build of the PWR owner. The test is single threaded: a "task" is a callback the
 * owner stubs run on demand, and a "tick" is a controllable clock advance. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint32_t TickType_t; /**< Tick counter. */
typedef int BaseType_t;      /**< FreeRTOS base type. */
typedef unsigned UBaseType_t;/**< FreeRTOS unsigned base type. */

#define pdTRUE ((BaseType_t)1)
#define pdFALSE ((BaseType_t)0)
#define pdPASS ((BaseType_t)1)
#define pdFAIL ((BaseType_t)0)
#define portMAX_DELAY ((TickType_t)0xFFFFFFFFu)
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portYIELD_FROM_ISR(woken) do { (void)(woken); } while (0)
