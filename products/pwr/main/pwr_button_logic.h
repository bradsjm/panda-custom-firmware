/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure button logic: debounce and the gesture classifier of the user button (GPIO10, active low). No driver call and no
 * timing source: callers pass the raw level and a monotonic millisecond count. Owner: PWR logic.
 * Gestures (products/pwr/DESIGN.md section 6.6). A press under 1 s toggles the relay on release. The protocol bind
 * trigger fires at the 2 s threshold while the button is still held, once per press, and the release of such a press
 * does nothing: the stock PWR injects its bind event at 2 s, without waiting for the release. A press over 10 s opens
 * the hotspot on release. A press from 1 s to 2 s does nothing. A press that is already held at boot is ignored.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/** A level change must be stable for this long before it counts, in milliseconds. */
#define PWR_BUTTON_DEBOUNCE_MS 50
/** A press shorter than this toggles the relay, in milliseconds. */
#define PWR_BUTTON_SHORT_MS 1000
/** A press of at least this length fires the protocol bind/unbind trigger while held, in milliseconds. */
#define PWR_BUTTON_BIND_HOLD_MS 2000
/** A press longer than this opens the hotspot, in milliseconds. */
#define PWR_BUTTON_HOTSPOT_MS 10000

/** Action of one sample. */
typedef enum {
    PWR_BUTTON_NONE = 0,  /**< No action. */
    PWR_BUTTON_TOGGLE,    /**< Toggle the relay. */
    PWR_BUTTON_BIND_HOLD, /**< Bind/unbind trigger of the two-second hold, fired once while held. */
    PWR_BUTTON_HOTSPOT    /**< Open the hotspot until restart. */
} pwr_button_action_t;

/** Debounce and press state. */
typedef struct {
    bool raw;             /**< Latest raw sample: true while the pin reads low (pressed). */
    int64_t raw_since_ms; /**< Time at which the raw level last changed. */
    bool pressed;         /**< Debounced state. */
    int64_t down_ms;      /**< Start of the current press: the time its level first appeared. */
    bool ignore;          /**< A press that began before boot is not released yet. */
    bool bind_sent;       /**< The two-second trigger of this press already fired, so its release does nothing more. */
} pwr_button_t;

/** Clears the state. held_at_boot is true when the pin reads pressed at start: that press is ignored until its release. */
void pwr_button_init(pwr_button_t *b, bool held_at_boot, int64_t now_ms);
/**
 * Takes one sample. Returns PWR_BUTTON_BIND_HOLD once when a held press reaches the threshold, else the action of a
 * press that this sample released, else PWR_BUTTON_NONE.
 */
pwr_button_action_t pwr_button_step(pwr_button_t *b, bool raw_pressed, int64_t now_ms);
/** True while a press or a level change is in progress, so the caller should sample quickly. */
bool pwr_button_active(const pwr_button_t *b);
