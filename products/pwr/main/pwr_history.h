/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure power history ring of the PWR owner: 60 one-second entries of active power in deciwatts, oldest first, with
 * 0xFFFF as the null marker of a second without a fresh valid reading. The owner task records one entry per whole
 * second and the web handler copies the ring. Pure C: only stdbool, stddef, and stdint, so the host tests run it
 * without ESP-IDF. Owner: PWR logic. Contract: products/pwr/API.md GET /api/power/history, phase3-contract.md
 * section 6.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Number of one-second entries the ring holds. */
#define PWR_HISTORY_LEN 60u
/** Null marker of one entry: that second had no fresh valid power reading. */
#define PWR_HISTORY_NULL 0xFFFFu
/** Largest storable entry in deciwatts (6553.4 W). A higher reading is clamped to it. */
#define PWR_HISTORY_MAX_DW 0xFFFEu

/** One power history ring. */
typedef struct {
    uint16_t entry[PWR_HISTORY_LEN]; /**< Deciwatts, or PWR_HISTORY_NULL. The oldest entry sits at head. */
    size_t head;                     /**< Index of the oldest entry. */
    size_t count;                    /**< Stored entries, 0 to PWR_HISTORY_LEN. */
    int64_t next_us;                 /**< Time of the next due second. */
} pwr_history_t;

/** Clears the ring and sets the next due second to now_us. The next record call appends the first entry. */
void pwr_history_init(pwr_history_t *h, int64_t now_us);
/**
 * Appends one entry for each whole second that passed since the last entry, at most PWR_HISTORY_LEN entries. The last
 * entry holds power_w when fresh is true, else null; the skipped seconds hold null. A negative or non-finite power_w is
 * null, and a value above PWR_HISTORY_MAX_DW is clamped to it. A call before the next due second appends nothing.
 * Returns the number of entries appended, so a long gap is proven to cost at most PWR_HISTORY_LEN appends.
 */
size_t pwr_history_record(pwr_history_t *h, int64_t now_us, bool fresh, double power_w);
/** Copies up to max entries oldest first and returns the number written, at most the stored count. */
size_t pwr_history_copy(const pwr_history_t *h, uint16_t *out, size_t max);
