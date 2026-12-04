/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure parser of the DDP packets that the receiver applies.
 *
 * It needs only pd.h types, so host tests compile it without ESP-IDF. The socket and the task
 * live in pd_ddp.c. Wire format: WLED wled00/e131.cpp and ESPAsyncE131.h.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pd.h"

/** Receive state of one DDP stream. */
typedef struct {
    pd_rgb_t back[PD_LED_MAX]; /**< Pixels written since the stream started. */
    bool push_seen;            /**< True after the first packet with the push flag. */
} pd_ddp_rx_t;

/** Result of one packet. */
typedef enum {
    PD_DDP_IGNORED = 0, /**< The packet is invalid or carries no pixel for this bar. Nothing changed. */
    PD_DDP_STORED,      /**< Pixels were written to the back buffer. Do not show them yet. */
    PD_DDP_COMMIT,      /**< Pixels were written, and the back buffer is now a complete frame to show. */
} pd_ddp_result_t;

/** Clears the back buffer and the push state for a new stream. */
void pd_ddp_rx_reset(pd_ddp_rx_t *rx);
/**
 * Applies one UDP payload of len bytes to the back buffer, clipped to led_count pixels.
 * A packet whose first pixel is at or past led_count is ignored and changes nothing; data past
 * led_count is dropped. led_count is the configured LED count, 1..PD_LED_MAX; 0 or a value past
 * PD_LED_MAX falls back to PD_LED_MAX.
 */
pd_ddp_result_t pd_ddp_rx_packet(pd_ddp_rx_t *rx, const uint8_t *buf, size_t len, size_t led_count);
