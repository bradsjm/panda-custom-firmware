/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure one-second graph ring of the Breath heater. It stores 600 static points, inserts explicit gaps for missed
 * seconds, and serves pages with an exclusive cursor and a lost-history flag.
 * Owner: Breath product, Slice C. Contract: system contract 8 "Graph contract", amendment U8, and 10.2.
 */
#include <string.h>

#include "breath_history.h"

/** Returns the sequence that follows s, with 32-bit wrap. */
static uint32_t next_seq(uint32_t s)
{
    return s + 1u;
}

void breath_history_init(breath_history_t *history)
{
    if (history != NULL) {
        memset(history, 0, sizeof(*history));
    }
}

/** Appends one stored point, overwriting the oldest when the ring is full. */
static void store(breath_history_t *history, const breath_point_t *point)
{
    if (history->count < BREATH_HISTORY_CAPACITY) {
        history->points[(history->head + history->count) % BREATH_HISTORY_CAPACITY] = *point;
        history->count++;
    } else {
        history->points[history->head] = *point;
        history->head = (history->head + 1u) % BREATH_HISTORY_CAPACITY;
    }
}

void breath_history_set_boot_id(breath_history_t *history, uint32_t boot_id)
{
    if (history != NULL) {
        history->boot_id = boot_id;
    }
}

void breath_history_push(breath_history_t *history, const breath_point_t *point)
{
    breath_point_t gap; /* Explicit gap for a missed second. */
    uint32_t s;         /* Sequence of the next stored point. */

    if (history == NULL || point == NULL) {
        return;
    }
    if (history->last_seq != 0u && point->s <= history->last_seq) {
        return;
    }
    if (history->last_seq != 0u) {
        for (s = next_seq(history->last_seq); s != point->s; s = next_seq(s)) {
            gap.s = s;
            gap.c = BREATH_DECI_INVALID;
            gap.e = BREATH_DECI_INVALID;
            gap.t = BREATH_DECI_INVALID;
            gap.f = 0u;
            store(history, &gap);
        }
    }
    store(history, point);
    history->last_seq = point->s;
}

uint32_t breath_history_get(const breath_history_t *history, uint32_t after, uint32_t limit,
                            breath_history_page_t *page)
{
    uint32_t copied = 0; /* Points in the page. */
    uint32_t i;

    if (history == NULL || page == NULL) {
        return 0;
    }
    page->boot_id = history->boot_id;
    page->next = after;
    page->lost = false;
    page->count = 0;
    if (limit > sizeof(page->points) / sizeof(page->points[0])) {
        limit = sizeof(page->points) / sizeof(page->points[0]);
    }
    for (i = 0; i < history->count && copied < limit; i++) {
        const breath_point_t *p = &history->points[(history->head + i) % BREATH_HISTORY_CAPACITY];

        if (p->s > after) {
            if (copied == 0u && after != 0u && p->s > next_seq(after) &&
                history->points[history->head].s > next_seq(after)) {
                page->lost = true;
            }
            page->points[copied++] = *p;
            page->next = p->s;
        }
    }
    page->count = copied;
    return copied;
}

bool breath_history_latest(const breath_history_t *history, breath_point_t *out)
{
    if (history == NULL || out == NULL || history->count == 0) {
        return false;
    }
    *out = history->points[(history->head + history->count - 1u) % BREATH_HISTORY_CAPACITY];
    return true;
}

uint32_t breath_history_elapsed(const breath_history_t *history, uint32_t second)
{
    if (history == NULL) {
        return 0u;
    }
    if (history->count == 0u) {
        return 1u;
    }
    if (second <= history->last_seq) {
        return 0u;
    }
    return second - history->last_seq;
}
