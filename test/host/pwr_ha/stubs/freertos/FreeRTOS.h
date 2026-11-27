/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host stub of FreeRTOS.h for the compiled pd_ha.c: the types and constants of the FreeRTOS API that it uses.
#pragma once
#include <stdint.h>

/** FreeRTOS boolean and base type. */
typedef int BaseType_t;
/** FreeRTOS unsigned type. */
typedef unsigned UBaseType_t;
/** FreeRTOS tick count type. */
typedef uint32_t TickType_t;
/** FreeRTOS task handle. */
typedef void *TaskHandle_t;

#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdFAIL 0
#define portMAX_DELAY 0xffffffffu
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
