/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Heap stubs for the owner host build: the figures only feed a diagnostic log line. */
#pragma once
#include <stddef.h>

#define MALLOC_CAP_8BIT 0x01  /**< Capability bit used by the heap call. */
#define MALLOC_CAP_INTERNAL 0x02 /**< Capability bit used by the heap call. */

size_t heap_caps_get_free_size(unsigned caps);
size_t heap_caps_get_minimum_free_size(unsigned caps);
size_t heap_caps_get_largest_free_block(unsigned caps);
