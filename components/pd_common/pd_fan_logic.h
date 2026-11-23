/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure duty measurement of the part-cooling fan PWM line.
 *
 * The printer drives the fan line at 200 Hz. This unit turns the edge stream of one line into a duty in
 * percent. It uses only the C standard library, so the host tests build it without ESP-IDF. The owner of
 * the edge state is pd_fan.c: its interrupt handler calls pd_fan_edge() and its reader calls
 * pd_fan_read(). The unit holds no lock. The caller serializes access.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/** Time without an edge in microseconds after which the line counts as steady, 50 ms. */
#define PD_FAN_STEADY_US 50000
/** Shortest accepted PWM period in microseconds, 200 Hz plus 25 percent: 267 Hz. */
#define PD_FAN_PERIOD_MIN_US 3750
/** Longest accepted PWM period in microseconds, 200 Hz minus 25 percent: 160 Hz. */
#define PD_FAN_PERIOD_MAX_US 6250

/** Edge state of one fan line. */
typedef struct {
    int level;           /**< Line level after the last edge: 1 high, 0 low. */
    int64_t last_edge_us; /**< Time of the last edge in microseconds. */
    int64_t rise_us;     /**< Time of the last rising edge in microseconds, 0 when no cycle is running. */
    int64_t high_us;     /**< High time of the running cycle in microseconds, valid when high_ok is true. */
    bool high_ok;        /**< True when high_us holds the falling edge of the running cycle. */
    int duty[3];         /**< The last three accepted duties in percent, oldest overwritten by duty_pos. */
    uint8_t duty_n;      /**< Number of valid entries in duty, 0..3. */
    uint8_t duty_pos;    /**< Next index to overwrite in duty. */
    int pct;             /**< Latest duty in percent 0..100, or -1 when no cycle was measured yet. */
} pd_fan_state_t;

/**
 * Starts a measurement at the given level and time.
 *
 * Sets pct to -1, clears the running cycle, and empties the duty window.
 *
 * @param s Edge state to initialize.
 * @param level Line level at the moment of the call: 1 high, 0 low.
 * @param now_us Current time in microseconds.
 */
void pd_fan_reset(pd_fan_state_t *s, int level, int64_t now_us);

/**
 * Accounts for one edge of the fan line. Constant work: no loops, no logging, no blocking calls.
 *
 * A gap of PD_FAN_STEADY_US or more ends a steady phase and sets pct to the old steady value. A level
 * equal to the stored level is a missed edge and clears the running cycle. A rising edge completes the
 * previous cycle and pushes its duty into the window; pct is the median of three accepted duties once the
 * window is full, else the newest duty. A falling edge ends the high time of the running cycle. A falling
 * edge without a running cycle clears the cycle.
 *
 * @param s Edge state to update.
 * @param level Line level after this edge: 1 high, 0 low.
 * @param now_us Time of this edge in microseconds.
 */
void pd_fan_edge(pd_fan_state_t *s, int level, int64_t now_us);

/**
 * Returns the fan duty in percent at the given time.
 *
 * A line without an edge for PD_FAN_STEADY_US or more is steady: 100 percent when high, 0 percent when
 * low. Otherwise returns the measured duty, or -1 when no cycle was measured yet.
 *
 * @param s Edge state to read.
 * @param now_us Current time in microseconds.
 * @return Duty 0..100, or -1 when no cycle was measured yet.
 */
int pd_fan_read(const pd_fan_state_t *s, int64_t now_us);
