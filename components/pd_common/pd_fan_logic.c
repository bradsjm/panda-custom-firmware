/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure duty measurement of the part-cooling fan PWM line.
 *
 * Owner: pd_fan.c, which serializes the calls. Contract: pd_fan_logic.h. The unit uses the C standard
 * library only, so test/host/fan runs it without ESP-IDF.
 */
#include "pd_fan_logic.h"

#include <stddef.h>

/** Number of duties the window keeps. */
#define PD_FAN_DUTY_WINDOW 3

/** Returns the median of three values. */
static int median3(int a, int b, int c)
{
    if (a > b) {
        /* Sort a and b. */
        int t = a;

        a = b;
        b = t;
    }
    if (b > c) {
        b = c;
    }
    return a > b ? a : b;
}

/** Appends one duty to the window, overwriting the oldest entry. */
static void push_duty(pd_fan_state_t *s, int duty)
{
    s->duty[s->duty_pos] = duty;
    s->duty_pos = (uint8_t)((s->duty_pos + 1) % PD_FAN_DUTY_WINDOW);
    if (s->duty_n < PD_FAN_DUTY_WINDOW) {
        s->duty_n++;
    }
}

void pd_fan_reset(pd_fan_state_t *s, int level, int64_t now_us)
{
    s->level = level;
    s->last_edge_us = now_us;
    s->rise_us = 0;
    s->high_us = 0;
    s->high_ok = false;
    s->duty[0] = 0;
    s->duty[1] = 0;
    s->duty[2] = 0;
    s->duty_n = 0;
    s->duty_pos = 0;
    s->pct = -1;
}

void pd_fan_edge(pd_fan_state_t *s, int level, int64_t now_us)
{
    if (now_us - s->last_edge_us >= PD_FAN_STEADY_US) {
        /* A steady phase ends here: the level was the duty, and the old cycle data no longer applies. */
        s->pct = s->level ? 100 : 0;
        s->rise_us = 0;
        s->high_ok = false;
        s->duty_n = 0;
        s->duty_pos = 0;
    }
    if (level == s->level) {
        /* The edge was missed: the running cycle is broken, and the last duty stays. */
        s->rise_us = 0;
        s->high_ok = false;
    } else if (level) {
        if (s->rise_us != 0 && s->high_ok) {
            /* The cycle since the previous rising edge is complete. */
            int64_t period = now_us - s->rise_us;

            if (period >= PD_FAN_PERIOD_MIN_US && period <= PD_FAN_PERIOD_MAX_US && s->high_us <= period) {
                /* Duty of the completed cycle in percent, rounded. */
                int duty = (int)((100 * s->high_us + period / 2) / period);

                push_duty(s, duty);
                s->pct = s->duty_n < PD_FAN_DUTY_WINDOW ? duty : median3(s->duty[0], s->duty[1], s->duty[2]);
            }
        }
        /* A rising edge starts a new cycle. */
        s->rise_us = now_us;
        s->high_ok = false;
    } else if (s->rise_us != 0 && !s->high_ok) {
        /* A falling edge ends the high time of the running cycle. */
        s->high_us = now_us - s->rise_us;
        s->high_ok = true;
    } else {
        /* A falling edge without a running cycle: the cycle is broken. */
        s->rise_us = 0;
        s->high_ok = false;
    }
    s->level = level;
    s->last_edge_us = now_us;
}

int pd_fan_read(const pd_fan_state_t *s, int64_t now_us)
{
    if (now_us - s->last_edge_us >= PD_FAN_STEADY_US) {
        /* A steady line: the level is the duty. */
        return s->level ? 100 : 0;
    }
    return s->pct;
}
