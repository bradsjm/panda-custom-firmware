/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pwr_button_logic.c.
 *
 * Invariants. (1) The gestures of DESIGN section 6.6 act on release by press length only: under 1 s toggles, 1 s to under 3 s
 * does nothing, 3 s to 10 s binds, over 10 s opens the hotspot; a hold never toggles, because a toggle on a long press would
 * switch mains by accident. (2) A press held at boot does nothing when it ends, because a download-mode or stuck button must
 * not switch the relay at boot. (3) The 50 ms debounce means a bounce or a short glitch never counts as a press, and the press
 * length does not include the debounce delay. No existing test covers the button: it is new, and the pin polarity is a
 * decoded assumption, so the test checks the logic on a logical "pressed" level, not the hardware. */
#include <string.h>

#include "pwr_button_logic.h"
#include "pwr_test.h"

/* Runs a press of down_ms starting at t, sampling every step_ms, and returns the first action seen. Time ends 200 ms after release. */
static pwr_button_action_t press(pwr_button_t *b, int64_t t, int64_t down_ms, int64_t step_ms)
{
    pwr_button_action_t act = PWR_BUTTON_NONE;
    int64_t now;
    for (now = t; now < t + down_ms + 200; now += step_ms) {
        pwr_button_action_t a = pwr_button_step(b, now < t + down_ms, now);
        if (a != PWR_BUTTON_NONE) {
            CHECK(act == PWR_BUTTON_NONE); /* Exactly one action per press. */
            act = a;
        }
    }
    return act;
}

static void test_gesture_lengths(void)
{
    const struct { int64_t ms; pwr_button_action_t want; } cases[] = {
        {80, PWR_BUTTON_TOGGLE}, {500, PWR_BUTTON_TOGGLE}, {990, PWR_BUTTON_TOGGLE},
        {1000, PWR_BUTTON_NONE}, {2000, PWR_BUTTON_NONE}, {2990, PWR_BUTTON_NONE},
        {3000, PWR_BUTTON_BIND}, {5000, PWR_BUTTON_BIND}, {10000, PWR_BUTTON_BIND},
        {10010, PWR_BUTTON_HOTSPOT}, {30000, PWR_BUTTON_HOTSPOT}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        pwr_button_t b;
        pwr_button_init(&b, false, 0);
        CHECK(press(&b, 1000, cases[i].ms, 10) == cases[i].want);
    }
    {   /* The length excludes the debounce delay and does not depend on the sample step. */
        pwr_button_t b;
        pwr_button_init(&b, false, 0);
        CHECK(press(&b, 1000, 950, 40) == PWR_BUTTON_TOGGLE);   /* The release is seen at the next sample: 40 ms resolution. */
        pwr_button_init(&b, false, 0);
        CHECK(press(&b, 1000, 3000, 40) == PWR_BUTTON_BIND);
    }
    {   /* A hold acts only on release: nothing happens while it is held. */
        pwr_button_t b;
        pwr_button_init(&b, false, 0);
        for (int64_t now = 100; now < 20000; now += 10) CHECK(pwr_button_step(&b, true, now) == PWR_BUTTON_NONE);
        CHECK(pwr_button_step(&b, false, 20000) == PWR_BUTTON_NONE);          /* Release starts: debounce first. */
        CHECK(pwr_button_step(&b, false, 20060) == PWR_BUTTON_HOTSPOT);
    }
}

static void test_boot_press_is_ignored(void)
{
    pwr_button_t b;
    pwr_button_init(&b, true, 0);
    CHECK(pwr_button_active(&b));
    CHECK(press(&b, 0, 0, 10) == PWR_BUTTON_NONE);                           /* Held at boot, released later: no action. */
    {
        int64_t now;
        pwr_button_init(&b, true, 0);
        for (now = 0; now < 400; now += 10) CHECK(pwr_button_step(&b, true, now) == PWR_BUTTON_NONE);
        for (now = 400; now < 600; now += 10) CHECK(pwr_button_step(&b, false, now) == PWR_BUTTON_NONE);
        CHECK(!pwr_button_active(&b));
        CHECK(press(&b, 1000, 300, 10) == PWR_BUTTON_TOGGLE);                /* The next press works. */
    }
    {   /* A boot press that lasted 5 s does not become a bind either. */
        int64_t now;
        pwr_button_init(&b, true, 0);
        for (now = 0; now < 5000; now += 10) pwr_button_step(&b, true, now);
        for (now = 5000; now < 5200; now += 10) CHECK(pwr_button_step(&b, false, now) == PWR_BUTTON_NONE);
    }
}

static void test_debounce(void)
{
    pwr_button_t b;
    int64_t now;
    pwr_button_init(&b, false, 0);
    /* Glitches shorter than 50 ms, also repeated, never count. */
    for (now = 100; now < 1000; now += 20) {
        CHECK(pwr_button_step(&b, ((now / 20) % 2) == 0, now) == PWR_BUTTON_NONE);
    }
    CHECK(!b.pressed);
    pwr_button_init(&b, false, 0);
    CHECK(pwr_button_step(&b, true, 100) == PWR_BUTTON_NONE);
    CHECK(pwr_button_step(&b, true, 140) == PWR_BUTTON_NONE && !b.pressed);   /* 40 ms: not yet. */
    CHECK(pwr_button_step(&b, false, 145) == PWR_BUTTON_NONE && !b.pressed);  /* Bounce back: restarts. */
    CHECK(pwr_button_step(&b, true, 150) == PWR_BUTTON_NONE);
    CHECK(pwr_button_step(&b, true, 199) == PWR_BUTTON_NONE && !b.pressed);
    CHECK(pwr_button_step(&b, true, 200) == PWR_BUTTON_NONE && b.pressed);    /* Stable for 50 ms. */
    CHECK(pwr_button_active(&b));
    /* A bounce inside the press does not end it. */
    CHECK(pwr_button_step(&b, false, 300) == PWR_BUTTON_NONE);
    CHECK(pwr_button_step(&b, true, 320) == PWR_BUTTON_NONE && b.pressed);
    CHECK(pwr_button_step(&b, false, 400) == PWR_BUTTON_NONE);
    CHECK(pwr_button_step(&b, false, 450) == PWR_BUTTON_TOGGLE);              /* Released at 400, held 250 ms. */
    CHECK(!pwr_button_active(&b));
}

int main(void)
{
    RUN(test_gesture_lengths);
    RUN(test_boot_press_is_ignored);
    RUN(test_debounce);
    REPORT();
}
