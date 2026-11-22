/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_thermostat.c.
 *
 * Contract under test: system contract 2.5 as simplified. The heater is released when the chamber reaches the
 * target. It is requested again only when the chamber is at least 2 C below the target and the heater has been off
 * for at least 2 s. A missing demand, a zero target, or an invalid or stale chamber releases heat at once. The
 * element is not evaluated: the bonded thermal cutoff and the self-limiting PTC cover it.
 *
 * Defect it detects: a thermostat that re-energizes inside the 2 s dwell, one that waits for the measured chamber to
 * fall 2 C below the target before releasing heat, one that keeps heat on with no demand or no usable chamber, or
 * one that turns the heater back on in the same pass that a stop occurred.
 *
 * Why no stronger test covers it: the thermal response of the real enclosure and the SSR are not available on the
 * host. The values here are the contract limits, not measured performance.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_thermostat.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _b = g_fail; fn(); printf("%s %s\n", g_fail == _b ? "ok  " : "FAIL", #fn); } while (0)

/** Builds one chamber view. */
static breath_sensor_view_t sensor(double c, uint32_t age_ms)
{
    breath_sensor_view_t v; /* View under construction. */

    memset(&v, 0, sizeof(v));
    v.valid = true;
    v.raw_valid = true;
    v.calibrated_valid = true;
    v.raw_c = c;
    v.c = c;
    v.guard_c = c;
    v.age_ms = age_ms;
    v.fault = BREATH_NTC_FAULT_NONE;
    v.table_range = BREATH_TABLE_WITHIN;
    return v;
}

/** Runs one regulation pass at now_us. */
static bool pass(breath_thermostat_state_t *st, uint64_t now_us, int16_t target, bool demand, double chamber,
                 breath_thermostat_out_t *out)
{
    breath_sensor_view_t c = sensor(chamber, 20u); /* Fresh chamber view. */

    breath_thermostat_step(st, target, demand, &c, now_us, out);
    return out->heat_request;
}

/** Target 55: off at 55.0, and on again only at or below 53.0 after 2 s off. */
static void test_thermostat_55c_band_and_dwell(void)
{
    breath_thermostat_state_t st;
    breath_thermostat_out_t out;
    uint64_t now = 1000000u;
    uint64_t off_us;

    breath_thermostat_init(&st, &out);
    CHECK(pass(&st, now, 55, true, 50.0, &out)); /* Below the band: heat starts. */
    CHECK(st.heat_on && st.last_off_us == 0u);
    now += BREATH_THERMOSTAT_PERIOD_US;
    CHECK(pass(&st, now, 55, true, 54.9, &out)); /* Still below the target: heat stays on. */
    now += BREATH_THERMOSTAT_PERIOD_US;
    CHECK(!pass(&st, now, 55, true, 55.0, &out)); /* At the target: heat is released. */
    CHECK(!st.heat_on && st.last_off_us == now);
    off_us = now;

    now = off_us + 100000u;
    CHECK(!pass(&st, now, 55, true, 53.1, &out)); /* Above target minus 2 C: no heat. */
    now = off_us + 1999999u;
    CHECK(!pass(&st, now, 55, true, 52.0, &out)); /* Inside the 2 s dwell: no heat. */
    now = off_us + 2000000u;
    CHECK(pass(&st, now, 55, true, 53.0, &out)); /* At 53.0 after 2 s: heat starts. */
    CHECK(st.heat_on);
}

/** No demand, a zero target, or an invalid or stale chamber releases heat at once. */
static void test_heat_off_without_waiting(void)
{
    breath_thermostat_state_t st;
    breath_thermostat_out_t out;
    breath_sensor_view_t c;
    uint64_t now = 1000000u;
    uint64_t off_us;

    breath_thermostat_init(&st, &out);
    CHECK(pass(&st, now, 55, true, 50.0, &out));
    now += 100000u;
    CHECK(!pass(&st, now, 55, false, 50.0, &out)); /* Demand gone: off in this pass. */
    CHECK(!st.heat_on && st.last_off_us == now);
    off_us = now;

    /* A zero target also releases heat. */
    now += 100000u;
    CHECK(!pass(&st, now, 0, true, 50.0, &out));
    CHECK(!st.heat_on);

    /* Heat is off immediately with a stale chamber, and the dwell counts from the stop. */
    now += 100000u;
    c = sensor(50.0, 100u);
    breath_thermostat_step(&st, 55, true, &c, now, &out);
    CHECK(!out.heat_request && !st.heat_on);

    /* Recovery re-arms only after the minimum off interval from the last stop. */
    now = off_us + 1999999u;
    CHECK(!pass(&st, now, 55, true, 50.0, &out));
    now = off_us + 2000000u;
    CHECK(pass(&st, now, 55, true, 50.0, &out));

    /* An invalid chamber while heating stops heat at once. */
    now += 100000u;
    c = sensor(50.0, 20u);
    c.valid = false;
    breath_thermostat_step(&st, 55, true, &c, now, &out);
    CHECK(!out.heat_request && !st.heat_on && st.last_off_us == now);
}

int main(void)
{
    RUN(test_thermostat_55c_band_and_dwell);
    RUN(test_heat_off_without_waiting);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
