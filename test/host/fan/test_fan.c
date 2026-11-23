/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for the pure fan duty logic (components/pd_common/pd_fan_logic.c).
 *
 * Contract: pd_fan_logic.h, and docs/hardware-jetpack-v2.md line 229 (the fan PWM line reads 200.0 Hz,
 * with 40 percent high at the 50 percent fan setting). This file protects:
 * - the duty of a 200 Hz train, rounded to whole percent, and the duty window's median of three;
 * - the steady-phase rule: a gap of 50 ms or more makes the level the duty;
 * - the missed-edge rules: a repeated level, a second falling edge, and an out-of-band period produce no
 *   new duty.
 *
 * Defect that makes it fail: an ISR that accepts a second falling edge without a rising edge in between,
 * a stuck level read as a cycle, a period outside 200 Hz +/-25 percent treated as a cycle, or a duty
 * window that reports an outlier instead of the median.
 *
 * Why no stronger test covers it: pd_fan.c needs the GPIO driver, esp_timer, and a FreeRTOS critical
 * section, so the pure unit is the whole reachable decision layer on the host. Only a device run can show
 * interrupt timing. No other host suite links pd_fan_logic.c. The expected duties below are literal
 * values derived from the documented rule, with a 200 Hz period of 5000 us.
 *
 * The tests use the C standard library only and print one line per case. The exit status is non-zero when
 * a case fails, so run.sh stops on the first failing run.
 */
#include <stdio.h>

#include "pd_fan_logic.h"

static int g_failures;

static void check(int condition, const char *what, int line)
{
    if (!condition) {
        printf("FAIL line %d: %s\n", line, what);
        g_failures++;
    }
}

#define CHECK(cond) check((cond) != 0, #cond, __LINE__)

/* Literal duty expectations. */
#define DUTY_40 40
#define DUTY_80 80

/** Feeds one complete 5000 us cycle: a rising edge at t, a falling edge high_us later. Returns the next t. */
static int64_t feed_cycle(pd_fan_state_t *s, int64_t t, int64_t high_us)
{
    pd_fan_edge(s, 1, t);
    pd_fan_edge(s, 0, t + high_us);
    return t + 5000;
}

/* A 200 Hz train with 2000 us high is 40 percent. */
static void test_train_40(void)
{
    pd_fan_state_t s;
    int64_t t = 1000;

    pd_fan_reset(&s, 0, t);
    CHECK(pd_fan_read(&s, t) == -1);
    CHECK(s.duty_n == 0 && s.pct == -1);
    /* The first rising edge starts a cycle; the next rising edge completes it. Five cycles fill the window. */
    for (int i = 0; i < 5; i++) {
        t = feed_cycle(&s, t, 2000);
    }
    CHECK(s.duty_n == 3);
    CHECK(pd_fan_read(&s, t) == DUTY_40);
    CHECK(s.pct == DUTY_40);
}

/* A second falling edge without a rising edge in between leaves the duty alone. */
static void test_second_falling(void)
{
    pd_fan_state_t s;
    int64_t t = 1000;

    pd_fan_reset(&s, 0, t);
    for (int i = 0; i < 5; i++) {
        t = feed_cycle(&s, t, 2000);
    }
    CHECK(s.pct == DUTY_40);
    /* The line is already low: this edge repeats the level and is not a cycle. */
    pd_fan_edge(&s, 0, t + 100);
    CHECK(s.pct == DUTY_40);
    CHECK(s.rise_us == 0);
    CHECK(!s.high_ok);
    CHECK(pd_fan_read(&s, t + 100) == DUTY_40);
    /* A rising edge soon after must not invent a duty from the stale cycle. */
    pd_fan_edge(&s, 1, t + 1000);
    CHECK(s.pct == DUTY_40);
}

/* A repeated rising level is a missed edge: it drops the running cycle and produces no duty. */
static void test_repeated_rising(void)
{
    pd_fan_state_t s;

    pd_fan_reset(&s, 0, 1000);
    pd_fan_edge(&s, 1, 1000);
    CHECK(s.rise_us == 1000);
    /* The level is already high: the falling edge was missed, so the cycle is broken. */
    pd_fan_edge(&s, 1, 1100);
    CHECK(s.rise_us == 0);
    pd_fan_edge(&s, 0, 2000);
    CHECK(s.rise_us == 0);
    CHECK(s.pct == -1);
    /* A later clean cycle measures again. */
    pd_fan_edge(&s, 1, 6000);
    pd_fan_edge(&s, 0, 8000);
    pd_fan_edge(&s, 1, 11000);
    CHECK(s.pct == DUTY_40);
}

/* A period of 2000 us is outside the 200 Hz band and is ignored. */
static void test_short_period_ignored(void)
{
    pd_fan_state_t s;

    pd_fan_reset(&s, 0, 1000);
    pd_fan_edge(&s, 1, 1000);
    pd_fan_edge(&s, 0, 1800);
    pd_fan_edge(&s, 1, 3000);
    CHECK(s.pct == -1);
    CHECK(s.duty_n == 0);
}

/* A period above 6250 us is outside the band and is ignored. */
static void test_long_period_ignored(void)
{
    pd_fan_state_t s;

    pd_fan_reset(&s, 0, 1000);
    pd_fan_edge(&s, 1, 1000);
    pd_fan_edge(&s, 0, 3000);
    /* 7000 us period: slower than 160 Hz. */
    pd_fan_edge(&s, 1, 8000);
    CHECK(s.pct == -1);
    CHECK(s.duty_n == 0);
}

/* One outlier duty among three keeps the median. */
static void test_median_of_three(void)
{
    pd_fan_state_t s;
    int64_t t = 1000;

    pd_fan_reset(&s, 0, t);
    /* Cycle 1 is 80 percent high: with one sample the newest duty is reported. */
    t = feed_cycle(&s, t, 4000);
    t = feed_cycle(&s, t, 2000);
    CHECK(s.duty_n == 1);
    CHECK(s.pct == DUTY_80);
    /* Two more 40 percent cycles fill the window: {80, 40, 40}. The median is 40. */
    t = feed_cycle(&s, t, 2000);
    t = feed_cycle(&s, t, 4000);
    CHECK(s.duty_n == 3);
    CHECK(s.duty[0] == DUTY_80 && s.duty[1] == DUTY_40 && s.duty[2] == DUTY_40);
    CHECK(s.pct == DUTY_40);
    /* One more 80 percent sample overwrites the oldest 80 percent entry: the median stays 40. */
    t = feed_cycle(&s, t, 4000);
    CHECK(s.pct == DUTY_40);
    /* A second 80 percent sample among the newest three makes it the median of {80, 80, 40}. */
    t = feed_cycle(&s, t, 4000);
    CHECK(s.duty[0] == DUTY_80 && s.duty[1] == DUTY_80 && s.duty[2] == DUTY_40);
    CHECK(s.pct == DUTY_80);
}

/* A 50 ms gap while high makes the level the duty. */
static void test_steady_gap(void)
{
    pd_fan_state_t s;

    pd_fan_reset(&s, 0, 0);
    pd_fan_edge(&s, 1, 1000);
    CHECK(pd_fan_read(&s, 30000) == -1);
    /* 50 ms after the rising edge the line was steady high; the falling edge records that. */
    pd_fan_edge(&s, 0, 1000 + PD_FAN_STEADY_US);
    CHECK(s.pct == 100);
    CHECK(s.duty_n == 0);
    CHECK(pd_fan_read(&s, 1000 + PD_FAN_STEADY_US) == 100);
}

/* A line without an edge for 50 ms reads its level. */
static void test_read_steady(void)
{
    pd_fan_state_t s;

    pd_fan_reset(&s, 1, 0);
    CHECK(pd_fan_read(&s, PD_FAN_STEADY_US - 1) == -1);
    CHECK(pd_fan_read(&s, PD_FAN_STEADY_US) == 100);
    pd_fan_reset(&s, 0, 0);
    CHECK(pd_fan_read(&s, PD_FAN_STEADY_US) == 0);
}

int main(void)
{
    test_train_40();
    test_second_falling();
    test_repeated_rising();
    test_short_period_ignored();
    test_long_period_ignored();
    test_median_of_three();
    test_steady_gap();
    test_read_steady();
    if (g_failures != 0) {
        printf("%d fan case(s) failed\n", g_failures);
        return 1;
    }
    printf("fan: all cases passed\n");
    return 0;
}
