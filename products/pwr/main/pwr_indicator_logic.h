/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure indicator logic of the status LED: the state priority, the colour and blink pattern of each state, and the WS2812
 * bit encoding. No driver call, no timing source: callers pass a monotonic millisecond count.
 * Owner: PWR logic. Hardware: one WS2812-style RGB pixel on GPIO4, decoded from the stock 1.0.0.1 image (gap G1).
 * Unverified on a device: the colour order and the LED part are inferred. See products/pwr/DESIGN.md section 6.6.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pwr_types.h"

/** Brightest channel value of any pattern. The LED is dim on purpose (0 to 255). */
#define PWR_IND_LEVEL 40
/** Number of SPI bytes of one pixel: eight bytes per colour, one byte per LED bit. */
#define PWR_IND_FRAME_BYTES 24
/** SPI byte that encodes an LED one bit at 6 MHz (stock value, high 4 of 8 SPI bits). */
#define PWR_IND_BYTE_ONE 0xF0
/** SPI byte that encodes an LED zero bit at 6 MHz (stock value, high 2 of 8 SPI bits). */
#define PWR_IND_BYTE_ZERO 0xC0

/** Indicator states. A larger value wins over a smaller one. */
typedef enum {
    PWR_IND_OFF = 0,     /**< Relay off and nothing to show: dark. */
    PWR_IND_RELAY_ON,    /**< Relay on: steady green. */
    PWR_IND_LINK_ERROR,  /**< Touch link lost or Wi-Fi and Touch channel conflict: steady amber. */
    PWR_IND_HOTSPOT,     /**< Hotspot running without a station connection: slow white blink. */
    PWR_IND_BIND,        /**< Touch bind window open: blue blink. */
    PWR_IND_OTA,         /**< Firmware update running: blue pulse. */
    PWR_IND_ALERT,       /**< Meter failure or welded relay alert: red blink. */
    PWR_IND_TRIP         /**< Protection trip latched: steady red. */
} pwr_ind_state_t;

/** One colour as the three channel values 0 to 255. */
typedef struct {
    uint8_t r; /**< Red. */
    uint8_t g; /**< Green. */
    uint8_t b; /**< Blue. */
} pwr_ind_rgb_t;

/** Returns the state to show for a snapshot. hotspot is true while the hotspot runs and the station is not connected. */
pwr_ind_state_t pwr_indicator_state(const pwr_snapshot_t *s, bool hotspot);
/**
 * Returns the wire word of a state for power.indicator of the web state document: "off", "relay_on", "link_error",
 * "hotspot", "bind", "ota", "alert", or "trip". The words are frozen API (products/pwr/API.md). A value outside the enum
 * returns "off".
 */
const char *pwr_indicator_name(pwr_ind_state_t state);
/** Returns the colour of a state at now_ms: the blink and pulse phases follow the clock. Steady states ignore it. */
pwr_ind_rgb_t pwr_indicator_color(pwr_ind_state_t state, uint32_t now_ms);
/**
 * Encodes a colour into the SPI bytes of one pixel: the channels in the order G, R, B (PWR_IND_ORDER in the source),
 * most significant bit first, one byte per bit.
 */
void pwr_indicator_encode(pwr_ind_rgb_t color, uint8_t out[PWR_IND_FRAME_BYTES]);
