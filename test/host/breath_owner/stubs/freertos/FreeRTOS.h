/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/** Host stub of FreeRTOS.h: critical sections are no-ops on one host thread. */
#pragma once
#include <stdint.h>

typedef struct {
    int dummy;
} portMUX_TYPE;

#define portMUX_INITIALIZER_UNLOCKED { 0 }

#define portENTER_CRITICAL(mux) ((void)(mux))
#define portEXIT_CRITICAL(mux) ((void)(mux))
#define portENTER_CRITICAL_ISR(mux) ((void)(mux))
#define portEXIT_CRITICAL_ISR(mux) ((void)(mux))
