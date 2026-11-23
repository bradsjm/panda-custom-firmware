/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure bounded one-second graph ring of the Breath heater (system contract 8). Static storage only: the owner passes
 * the ring, and the web layer copies a page without taking a module lock.
 * Owner: Breath product, Slice C. Contract: system contract 8 "Graph contract", amendment U8, and 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "breath_types.h"

/** One graph page. */
typedef struct {
    uint32_t boot_id;    /**< Boot identifier of the points. */
    uint32_t next;       /**< Sequence of the newest returned point; after when the page is empty. */
    bool lost;           /**< Older points were overwritten before this page. */
    uint32_t count;      /**< Number of valid entries in points. */
    breath_point_t points[120]; /**< Points in sequence order. */
} breath_history_page_t;

/** The ring. */
typedef struct {
    breath_point_t points[BREATH_HISTORY_CAPACITY]; /**< Static ring storage. */
    uint32_t head;       /**< Index of the oldest point. */
    uint32_t count;      /**< Number of stored points. */
    uint32_t last_seq;   /**< Sequence of the newest point, 0 before the first. */
    uint32_t boot_id;    /**< Boot identifier carried by every page (amendment G-C3). */
} breath_history_t;

/** Clears the ring. Start empty after every boot. */
void breath_history_init(breath_history_t *history);
/** Sets the boot identifier that pages carry. */
void breath_history_set_boot_id(breath_history_t *history, uint32_t boot_id);
/** Appends one point. A sequence that is not last_seq + 1 is stored as a gap. */
void breath_history_push(breath_history_t *history, const breath_point_t *point);
/** Copies up to limit points newer than after into page. Returns the number copied. */
uint32_t breath_history_get(const breath_history_t *history, uint32_t after, uint32_t limit,
                            breath_history_page_t *page);
/** Returns the newest point, or false when the ring is empty. */
bool breath_history_latest(const breath_history_t *history, breath_point_t *out);
/**
 * Returns how many whole seconds the ring still has to cover before second. An empty ring needs one point, a ring
 * that already holds second needs none, and a stall of several seconds needs every missed second. A NULL ring
 * returns 0.
 */
uint32_t breath_history_elapsed(const breath_history_t *history, uint32_t second);
