/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pwr_button_logic.c.
 *
 * Contract (P11 and DESIGN section 6.6): the protocol bind trigger fires once at the two-second threshold while the
 * button is held and its release does nothing more; a press under 1 s toggles the relay on release; a press from 1 s to
 * 2 s does nothing; a press over 10 s opens the hotspot on release, also when the 2 s trigger already ran; a press held
 * at boot never acts; the 50 ms debounce keeps a bounce or glitch out of the press length.
 *
 * Defects these tests catch: a bind that waits for the release (the stock injects it at 2 s), a release that sends a
 * second bind, a bind threshold applied to a boot-held press, a hotspot lost because the bind flag suppresses the
 * release action, and a press length that includes the debounce delay.
 *
 * Why no stronger test covers it: the GPIO edge, the pin polarity, and the real polling loop need a device. This pure
 * unit is the whole host-reachable decision layer; the hardware polarity stays a decoded assumption, so the tests drive
 * a logical "pressed" level.
 */
#include <string.h>

#include "pwr_button_logic.h"
#include "pwr_test.h"

/* Actions of one press, in order. The 2 s trigger and a >10 s hotspot are two separate actions of one press. */
typedef struct {
    pwr_button_action_t first;
    pwr_button_action_t second;
    int count;
} press_result_t;

/* Runs a press of down_ms starting at t, sampling every step_ms. Time ends 200 ms after the release. */
static press_result_t press(pwr_button_t *b, int64_t t, int64_t down_ms, int64_t step_ms)
{
    press_result_t res;
    int64_t now;

    memset(&res, 0, sizeof(res));
    res.first = PWR_BUTTON_NONE;
    res.second = PWR_BUTTON_NONE;
    for (now = t; now < t + down_ms + 200; now += step_ms) {
        pwr_button_action_t a = pwr_button_step(b, now < t + down_ms, now);

        if (a != PWR_BUTTON_NONE) {
            CHECK(res.count < 2); /* At most the 2 s trigger and the hotspot action. */
            if (res.count == 0) {
                res.first = a;
            } else {
                res.second = a;
            }
            res.count++;
        }
    }
    return res;
}

static void test_gesture_lengths(void)
{
    const struct { int64_t ms; pwr_button_action_t first; pwr_button_action_t second; } cases[] = {
        {80, PWR_BUTTON_TOGGLE, PWR_BUTTON_NONE},
        {500, PWR_BUTTON_TOGGLE, PWR_BUTTON_NONE},
        {990, PWR_BUTTON_TOGGLE, PWR_BUTTON_NONE},
        {1000, PWR_BUTTON_NONE, PWR_BUTTON_NONE},
        {1990, PWR_BUTTON_NONE, PWR_BUTTON_NONE},
        {2990, PWR_BUTTON_BIND_HOLD, PWR_BUTTON_NONE},
        {10000, PWR_BUTTON_BIND_HOLD, PWR_BUTTON_NONE},  /* The hotspot needs a length over 10 s. */
        {10010, PWR_BUTTON_BIND_HOLD, PWR_BUTTON_HOTSPOT},
        {30000, PWR_BUTTON_BIND_HOLD, PWR_BUTTON_HOTSPOT}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        pwr_button_t b;
        press_result_t r;

        pwr_button_init(&b, false, 0);
        r = press(&b, 1000, cases[i].ms, 10);
        CHECK(r.first == cases[i].first && r.second == cases[i].second);
    }
    {   /* The stock trigger fires while the level is still held, at 2 s and not one millisecond later. A length that
         * reaches the threshold only on the release sample would fail here. */
        pwr_button_t b;

        pwr_button_init(&b, false, 0);
        CHECK(pwr_button_step(&b, true, 1000) == PWR_BUTTON_NONE);
        CHECK(pwr_button_step(&b, true, 1050) == PWR_BUTTON_NONE); /* Debounced: the press starts at 1000. */
        CHECK(pwr_button_step(&b, true, 2999) == PWR_BUTTON_NONE); /* One millisecond before the threshold. */
        CHECK(pwr_button_step(&b, true, 3000) == PWR_BUTTON_BIND_HOLD);
        CHECK(pwr_button_step(&b, true, 3010) == PWR_BUTTON_NONE); /* Once per press. */
        CHECK(pwr_button_step(&b, false, 3020) == PWR_BUTTON_NONE); /* Release: the debounce comes first. */
        CHECK(pwr_button_step(&b, false, 3070) == PWR_BUTTON_NONE); /* No second bind on the release. */
    }
    {   /* A release that reaches the threshold before any sample fires it sends its one bind on the release. */
        pwr_button_t b;
        press_result_t r;

        pwr_button_init(&b, false, 0);
        r = press(&b, 1000, 2000, 100);
        CHECK(r.first == PWR_BUTTON_BIND_HOLD && r.count == 1);
    }
    {   /* The length excludes the debounce delay and does not depend on the sample step. */
        pwr_button_t b;
        press_result_t r;

        pwr_button_init(&b, false, 0);
        CHECK(press(&b, 1000, 950, 40).first == PWR_BUTTON_TOGGLE); /* The release is seen at the next sample. */
        pwr_button_init(&b, false, 0);
        r = press(&b, 1000, 2500, 40);
        CHECK(r.first == PWR_BUTTON_BIND_HOLD && r.count == 1);     /* One trigger, no release replay. */
    }
    {   /* While held the trigger fires once at 2 s and only the release of a >10 s press acts again. */
        pwr_button_t b;
        int64_t now;
        int64_t bind_at = -1;
        int bind_count = 0;

        pwr_button_init(&b, false, 0);
        for (now = 100; now < 20000; now += 10) {
            if (pwr_button_step(&b, true, now) == PWR_BUTTON_BIND_HOLD) {
                bind_count++;
                bind_at = now;
            }
        }
        CHECK(bind_count == 1);
        CHECK(bind_at == 2100); /* The press starts at 100, so a trigger delayed past the 2 s threshold fails here. */
        CHECK(pwr_button_step(&b, false, 20000) == PWR_BUTTON_NONE);          /* Release starts: debounce first. */
        CHECK(pwr_button_step(&b, false, 20060) == PWR_BUTTON_HOTSPOT);
    }
}

static void test_boot_press_is_ignored(void)
{
    pwr_button_t b;
    pwr_button_init(&b, true, 0);
    CHECK(pwr_button_active(&b));
    CHECK(press(&b, 0, 0, 10).first == PWR_BUTTON_NONE);          /* Held at boot, released later: no action. */
    {
        int64_t now;
        pwr_button_init(&b, true, 0);
        for (now = 0; now < 400; now += 10) CHECK(pwr_button_step(&b, true, now) == PWR_BUTTON_NONE);
        for (now = 400; now < 600; now += 10) CHECK(pwr_button_step(&b, false, now) == PWR_BUTTON_NONE);
        CHECK(!pwr_button_active(&b));
        CHECK(press(&b, 1000, 300, 10).first == PWR_BUTTON_TOGGLE); /* The next press works. */
    }
    {   /* A boot press longer than 2 s fires no bind trigger, and its release does nothing. */
        int64_t now;
        pwr_button_init(&b, true, 0);
        for (now = 0; now < 5000; now += 10) CHECK(pwr_button_step(&b, true, now) == PWR_BUTTON_NONE);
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
    /* A bounce inside the press does not end it and does not lose the 2 s trigger. */
    CHECK(pwr_button_step(&b, false, 300) == PWR_BUTTON_NONE);
    CHECK(pwr_button_step(&b, true, 320) == PWR_BUTTON_NONE && b.pressed);
    CHECK(pwr_button_step(&b, false, 400) == PWR_BUTTON_NONE);
    CHECK(pwr_button_step(&b, false, 450) == PWR_BUTTON_TOGGLE);              /* Released at 400, held 250 ms. */
    CHECK(!pwr_button_active(&b));
    /* The threshold still fires once after a bounce that restarts the press level. */
    pwr_button_init(&b, false, 0);
    CHECK(pwr_button_step(&b, true, 100) == PWR_BUTTON_NONE);
    CHECK(pwr_button_step(&b, true, 200) == PWR_BUTTON_NONE && b.pressed);
    CHECK(pwr_button_step(&b, false, 300) == PWR_BUTTON_NONE);                /* Bounce: the release is unstabilized. */
    CHECK(pwr_button_step(&b, true, 320) == PWR_BUTTON_NONE);
    CHECK(pwr_button_step(&b, true, 2300) == PWR_BUTTON_BIND_HOLD);
}

int main(void)
{
    RUN(test_gesture_lengths);
    RUN(test_boot_press_is_ignored);
    RUN(test_debounce);
    REPORT();
}
