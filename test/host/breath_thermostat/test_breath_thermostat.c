/*
 * Host tests for products/breath/main/breath_thermostat.c.
 *
 * Contract under test: system contract 2.5 (one-second means, 10-mean slope, 8 s prediction clamped to 4 C, off at
 * predicted target, on 2 C below target, 2 s minimum off, 74/68 C element foldback).
 *
 * Defect it detects: regulation that waits for the measured chamber to reach the target (overshoot), ignores the
 * prediction or its clamp, re-energizes inside 2 s, or heats the element at or above 74 C.
 *
 * Why no stronger test covers it: the thermal response of the real enclosure, the SSR, and the sample timing are not
 * available on the host. The values here are the contract limits, not measured performance.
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

/** Builds one fresh sensor view. */
static breath_sensor_view_t sensor(double c, double guard, uint32_t age_ms)
{
    breath_sensor_view_t v; /* View under construction. */

    memset(&v, 0, sizeof(v));
    v.valid = true;
    v.raw_valid = true;
    v.calibrated_valid = true;
    v.raw_c = guard;
    v.c = c;
    v.guard_c = guard;
    v.age_ms = age_ms;
    v.fault = BREATH_NTC_FAULT_NONE;
    v.table_range = BREATH_TABLE_WITHIN;
    return v;
}

/** Runs one 100 ms pass. */
static bool pass(breath_thermostat_state_t *st, uint64_t *now, int16_t target, double chamber, double element,
                 breath_thermostat_out_t *out)
{
    breath_sensor_view_t c = sensor(chamber, chamber, 20);
    breath_sensor_view_t e = sensor(element, element, 20);

    *now += BREATH_THERMOSTAT_PERIOD_US;
    breath_thermostat_step(st, target, true, &c, &e, *now, out);
    return out->heat_request;
}

static void test_on_band_and_prediction(void)
{
    breath_thermostat_state_t st;
    breath_thermostat_out_t out;
    uint64_t now = 0;
    double chamber = 40.0;
    bool heat = false;

    breath_thermostat_init(&st, &out);
    for (unsigned i = 0; i < 100; i++) {
        heat = pass(&st, &now, 50, chamber, 50.0, &out);
        if (!heat) {
            break;
        }
        chamber += 0.1; /* 1.0 C/s rise: the 8 s prediction adds 4 C. */
    }
    CHECK(!heat);
    CHECK(out.have_slope && out.slope_c_s > 0.9 && out.slope_c_s < 1.1);
    CHECK(out.have_predicted && out.predicted_c > chamber + 3.0);
    /* Chamber is about 46 C, below the target, but predicted 50 C released heat. */
    CHECK(chamber < 50.0 && !out.heat_request && out.at_target);
    CHECK(st.heat_on == false);
    CHECK(st.last_off_us == now);
}

static void test_min_off(void)
{
    breath_thermostat_state_t st;
    breath_thermostat_out_t out;
    uint64_t now = 0;
    breath_sensor_view_t c = sensor(40.0, 40.0, 20);
    breath_sensor_view_t e = sensor(50.0, 50.0, 20);

    breath_thermostat_init(&st, &out);
    breath_thermostat_step(&st, 50, true, &c, &e, now, &out);
    CHECK(out.heat_request);
    /* Stop by target then drop far below target inside the 2 s interval. */
    c.c = c.guard_c = 50.0;
    breath_thermostat_step(&st, 50, true, &c, &e, now + 100000, &out);
    CHECK(!out.heat_request);
    c.c = c.guard_c = 46.0;
    breath_thermostat_step(&st, 50, true, &c, &e, now + 100000 + BREATH_THERMOSTAT_MIN_OFF_US - 1, &out);
    CHECK(!out.heat_request);
    breath_thermostat_step(&st, 50, true, &c, &e, now + 100000 + BREATH_THERMOSTAT_MIN_OFF_US, &out);
    CHECK(out.heat_request);
}

static void test_foldback(void)
{
    breath_thermostat_state_t st;
    breath_thermostat_out_t out;
    breath_sensor_view_t c = sensor(40.0, 40.0, 20);
    breath_sensor_view_t e = sensor(74.0, 74.0, 20);

    breath_thermostat_init(&st, &out);
    breath_thermostat_step(&st, 50, true, &c, &e, 1000000, &out);
    CHECK(!out.heat_request && out.foldback);
    e = sensor(67.9, 67.9, 20);
    breath_thermostat_step(&st, 50, true, &c, &e, 3100000, &out);
    CHECK(out.heat_request && !out.foldback);
    e = sensor(70.0, 70.0, 20);
    breath_thermostat_step(&st, 50, true, &c, &e, 5200000, &out);
    CHECK(!out.heat_request);
    c = sensor(40.0, 40.0, 99);
    e = sensor(50.0, 50.0, 99);
    breath_thermostat_step(&st, 50, true, &c, &e, 7300000, &out);
    CHECK(out.heat_request);
    c = sensor(40.0, 40.0, 100); /* A 100 ms sample is stale at the boundary. */
    breath_thermostat_step(&st, 50, true, &c, &e, 7400000, &out);
    CHECK(!out.heat_request);
}

int main(void)
{
    RUN(test_on_band_and_prediction);
    RUN(test_min_off);
    RUN(test_foldback);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
