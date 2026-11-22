/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure button logic. See pwr_button_logic.h.
 * Owner: PWR logic.
 */
#include "pwr_button_logic.h"

void pwr_button_init(pwr_button_t *b, bool held_at_boot, int64_t now_ms)
{
    b->raw = held_at_boot;
    b->raw_since_ms = now_ms;
    b->pressed = held_at_boot;
    b->down_ms = now_ms;
    b->ignore = held_at_boot;
}

pwr_button_action_t pwr_button_step(pwr_button_t *b, bool raw_pressed, int64_t now_ms)
{
    int64_t held;                              /* Length of the finished press. */
    pwr_button_action_t act = PWR_BUTTON_NONE; /* Action of a finished press. */

    if (raw_pressed != b->raw) {
        b->raw = raw_pressed;
        b->raw_since_ms = now_ms; /* Every change restarts the stability time, so a bounce never counts. */
    }
    if (b->raw == b->pressed || now_ms - b->raw_since_ms < PWR_BUTTON_DEBOUNCE_MS) {
        return PWR_BUTTON_NONE;
    }
    b->pressed = b->raw;
    if (b->pressed) {
        b->down_ms = b->raw_since_ms; /* The press began when its level first appeared. */
        return PWR_BUTTON_NONE;
    }
    held = b->raw_since_ms - b->down_ms; /* The release began when the high level first appeared. */
    if (b->ignore) {
        b->ignore = false; /* The press from before boot ends here and does nothing. */
        return PWR_BUTTON_NONE;
    }
    if (held < PWR_BUTTON_SHORT_MS) {
        act = PWR_BUTTON_TOGGLE;
    } else if (held >= PWR_BUTTON_BIND_MIN_MS && held <= PWR_BUTTON_BIND_MAX_MS) {
        act = PWR_BUTTON_BIND;
    } else if (held > PWR_BUTTON_BIND_MAX_MS) {
        act = PWR_BUTTON_HOTSPOT;
    }
    return act;
}

bool pwr_button_active(const pwr_button_t *b)
{
    return b->pressed || b->raw != b->pressed;
}
