/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * PWR power history ring. See pwr_history.h.
 * Owner: PWR logic. The owner task records; the HTTP server task copies. The ring holds no locks and allocates nothing.
 */
#include <math.h>

#include "pwr_history.h"

/** Appends one entry. It replaces the oldest entry when the ring is full. */
static void push(pwr_history_t *h, uint16_t value)
{
    if (h->count < PWR_HISTORY_LEN) {
        h->entry[(h->head + h->count) % PWR_HISTORY_LEN] = value;
        h->count++;
        return;
    }
    h->entry[h->head] = value;
    h->head = (h->head + 1u) % PWR_HISTORY_LEN;
}

/** Returns the storable entry of one reading: null for a stale, negative, or non-finite value, else deciwatts. */
static uint16_t encode(bool fresh, double power_w)
{
    double dw; /* Deciwatts as a double, so a huge finite value cannot overflow the cast. */

    if (!fresh || !isfinite(power_w) || power_w < 0.0) {
        return PWR_HISTORY_NULL;
    }
    dw = power_w * 10.0;
    if (dw >= (double)PWR_HISTORY_MAX_DW) {
        return PWR_HISTORY_MAX_DW;
    }
    return (uint16_t)(dw + 0.5);
}

void pwr_history_init(pwr_history_t *h, int64_t now_us)
{
    size_t i; /* Entry index. */

    for (i = 0; i < PWR_HISTORY_LEN; i++) {
        h->entry[i] = PWR_HISTORY_NULL;
    }
    h->head = 0;
    h->count = 0;
    h->next_us = now_us;
}

size_t pwr_history_record(pwr_history_t *h, int64_t now_us, bool fresh, double power_w)
{
    int64_t elapsed; /* Time since the next due second. */
    size_t due;      /* Entries this call appends. */
    size_t i;        /* Entry index of the null fill. */

    if (now_us < h->next_us) {
        return 0;
    }
    elapsed = now_us - h->next_us;
    if (elapsed >= (int64_t)PWR_HISTORY_LEN * 1000000) {
        due = PWR_HISTORY_LEN; /* A long gap fills the ring and keeps the newest value last. */
    } else {
        due = (size_t)(elapsed / 1000000) + 1u;
    }
    for (i = 1; i < due; i++) {
        push(h, PWR_HISTORY_NULL);
    }
    push(h, encode(fresh, power_w));
    /* The next due second is the first one after now, so a capped gap leaves no backlog for the next call. */
    h->next_us = now_us + (1000000 - elapsed % 1000000);
    return due;
}

size_t pwr_history_copy(const pwr_history_t *h, uint16_t *out, size_t max)
{
    size_t n = h->count < max ? h->count : max; /* Entries to copy. */
    size_t i;                                   /* Entry index. */

    for (i = 0; i < n; i++) {
        out[i] = h->entry[(h->head + i) % PWR_HISTORY_LEN];
    }
    return n;
}
