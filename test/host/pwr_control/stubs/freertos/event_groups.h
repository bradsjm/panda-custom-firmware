/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Event-group stubs for the single-threaded owner host build. A wait runs the registered owner pump (the owner task
 * applying queued events), or advances the controlled clock to the timeout when no pump is enabled. */
#pragma once
#include "FreeRTOS.h"

typedef uint32_t EventBits_t;         /**< Event bit mask. */
typedef struct stub_eg *EventGroupHandle_t; /**< Fake event group. */

EventGroupHandle_t xEventGroupCreate(void);
EventBits_t xEventGroupSetBits(EventGroupHandle_t eg, EventBits_t bits);
EventBits_t xEventGroupClearBits(EventGroupHandle_t eg, EventBits_t bits);
EventBits_t xEventGroupGetBits(EventGroupHandle_t eg);
EventBits_t xEventGroupWaitBits(EventGroupHandle_t eg, EventBits_t bits, BaseType_t clear, BaseType_t wait_all,
                                TickType_t ticks);
