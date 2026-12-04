/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Status LED driver of the PWR: one WS2812-style RGB pixel on GPIO4 through SPI2 (MOSI only, 6 MHz, one SPI byte per LED
 * bit), as decoded from the stock image (gap G1). The owner task calls it; the driver creates no task. A driver failure
 * never changes an output: the LED just stays unlit. Owner: PWR integration.
 */
#pragma once

#include <stdint.h>

#include "pwr_types.h"

/** Starts the SPI bus and the pixel. Logs and leaves the indicator disabled when the bus cannot start. Owner task only. */
void pwr_indicator_start(void);
/** Shows the state of a snapshot. hotspot is true while the hotspot runs without a station connection; the owner passes the value it already read, so the driver makes no network call. Rate limited and sends only when the colour changed. Owner task only. */
void pwr_indicator_update(const pwr_snapshot_t *snap, int64_t now_us, bool hotspot);
/** Safe mode: sends one dark frame so that no stale colour stays lit, then releases the pin and the bus. Call from the startup hook. */
void pwr_indicator_safe_off(void);
