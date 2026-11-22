/*
 * Host tests for products/breath/main/breath_safety.c.
 *
 * Contract under test: system contract 3 (80 C either-channel cutoff, 65 C chamber limit, 100 ms staleness, sensor
 * faults, 74 C foldback inhibit, failed-heater 2 C/10 s, not-warming, welded 12 s grace plus 10 s rise, and the 30 s
 * fault-clear cool window).
 *
 * Defect it detects: a cutoff that uses only one channel or the calibrated value alone, a stale or faulty sensor that
 * still permits heat, a failed-heater pass on no rise, a welded trip from the normal residual rise, a missed sustained
 * off-state rise, or a fault clear before 30 s below 40 C.
 *
 * Why no stronger test covers it: the ADC, SSR, physical mains, and the 1 ms ISR are not available on the host. The
 * detector's thermal inputs are injected values, not a measured enclosure.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_safety.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _b = g_fail; fn(); printf("%s %s\n", g_fail == _b ? "ok  " : "FAIL", #fn); } while (0)

static breath_sensor_view_t view(double c, breath_ntc_fault_t fault, uint32_t age)
{
    breath_sensor_view_t v; /* View under construction. */

    memset(&v, 0, sizeof(v));
    v.valid = true;
    v.raw_valid = true;
    v.calibrated_valid = true;
    v.raw_c = c;
    v.c = c;
    v.guard_c = c;
    v.age_ms = age;
    v.fault = fault;
    v.table_range = BREATH_TABLE_WITHIN;
    return v;
}

static void test_cutoffs(void)
{
    breath_safety_state_t st;
    breath_safety_out_t out;
    breath_sensor_view_t c = view(60.0, BREATH_NTC_FAULT_NONE, 20);
    breath_sensor_view_t e = view(50.0, BREATH_NTC_FAULT_NONE, 20);

    breath_safety_init(&st, &out);
    c = view(60.0, BREATH_NTC_FAULT_NONE, 20);
    e = view(73.9, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, false, 0, &out);
    CHECK(!out.latch_new && !st.latched);
    CHECK(out.heat_allowed);
    c = view(80.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, false, 100000, &out);
    CHECK(out.latch_new && st.latched && st.fault == BREATH_FAULT_CUTOFF);
    CHECK(!out.heat_allowed && out.blower_required);
    breath_safety_init(&st, &out);
    c = view(64.9, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, false, 0, &out);
    CHECK(!st.latched);
    c = view(65.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, false, 100000, &out);
    CHECK(st.fault == BREATH_FAULT_OVERTEMP);
    breath_safety_init(&st, &out);
    c = view(40.0, BREATH_NTC_FAULT_NONE, 20);
    e = view(80.0, BREATH_NTC_FAULT_NONE, 20); /* Either channel trips the cutoff. */
    breath_safety_step(&st, &c, &e, NULL, false, false, 0, &out);
    CHECK(st.fault == BREATH_FAULT_CUTOFF);
}

static void test_stale_and_sensor(void)
{
    breath_safety_state_t st;
    breath_safety_out_t out;
    breath_sensor_view_t c = view(30.0, BREATH_NTC_FAULT_NONE, 99);
    breath_sensor_view_t e = view(30.0, BREATH_NTC_FAULT_NONE, 20);

    breath_safety_init(&st, &out);
    breath_safety_step(&st, &c, &e, NULL, false, false, 0, &out);
    CHECK(!st.latched);
    c = view(30.0, BREATH_NTC_FAULT_NONE, 100);
    breath_safety_step(&st, &c, &e, NULL, false, false, 100000, &out);
    CHECK(st.fault == BREATH_FAULT_STALE);
    breath_safety_init(&st, &out);
    c = view(30.0, BREATH_NTC_FAULT_OPEN, 20);
    breath_safety_step(&st, &c, &e, NULL, true, true, 0, &out);
    CHECK(st.fault == BREATH_FAULT_SENSOR_OPEN && !out.heat_allowed);
    breath_safety_init(&st, &out);
    e = view(30.0, BREATH_NTC_FAULT_SHORT, 20);
    c = view(30.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, true, true, 0, &out);
    CHECK(st.fault == BREATH_FAULT_SENSOR_SHORT);
    breath_safety_init(&st, &out);
    e = view(74.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, true, true, 0, &out);
    CHECK(!st.latched && out.inhibit && out.inhibit_code == BREATH_INHIBIT_CODE_FOLDBACK);
    CHECK(!out.heat_allowed);
}

static void test_failed_heater(void)
{
    breath_safety_state_t st;
    breath_safety_out_t out;
    breath_sensor_view_t c = view(30.0, BREATH_NTC_FAULT_NONE, 20);
    breath_sensor_view_t e = view(50.0, BREATH_NTC_FAULT_NONE, 20);

    breath_safety_init(&st, &out);
    breath_safety_step(&st, &c, &e, NULL, true, true, 1, &out);
    breath_safety_step(&st, &c, &e, NULL, true, true, 5000000, &out);
    e = view(51.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, true, 10000001, &out);
    CHECK(st.fault == BREATH_FAULT_FAILED_HEATER && out.evidence.failed_heater);
    breath_safety_init(&st, &out);
    e = view(50.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, true, true, 1, &out);
    breath_safety_step(&st, &c, &e, NULL, true, true, 5000000, &out);
    e = view(52.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, true, 10000001, &out);
    CHECK(!st.latched);
}

static void test_welded_and_residual(void)
{
    breath_safety_state_t st;
    breath_safety_out_t out;
    breath_sensor_view_t c = view(30.0, BREATH_NTC_FAULT_NONE, 20);
    breath_sensor_view_t e = view(40.0, BREATH_NTC_FAULT_NONE, 20);

    breath_safety_init(&st, &out);
    breath_safety_step(&st, &c, &e, NULL, false, false, 0, &out);
    e = view(43.0, BREATH_NTC_FAULT_NONE, 20); /* Normal residual rise ends inside the grace. */
    c = view(31.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, false, BREATH_WELDED_GRACE_US, &out);
    e = view(43.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, false, BREATH_WELDED_GRACE_US + BREATH_WELDED_WINDOW_US, &out);
    CHECK(!st.latched);
    breath_safety_init(&st, &out);
    c = view(30.0, BREATH_NTC_FAULT_NONE, 20);
    e = view(40.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, false, 0, &out);
    e = view(43.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, false, BREATH_WELDED_GRACE_US, &out);
    e = view(47.0, BREATH_NTC_FAULT_NONE, 20); /* Sustained rise after the grace. */
    c = view(31.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, false, BREATH_WELDED_GRACE_US + BREATH_WELDED_WINDOW_US, &out);
    CHECK(st.fault == BREATH_FAULT_WELDED && out.evidence.welded);
    CHECK(out.blower_required);
}

static void test_not_warming_and_clear(void)
{
    breath_safety_state_t st;
    breath_safety_out_t out;
    breath_sensor_view_t c = view(30.0, BREATH_NTC_FAULT_NONE, 20);
    breath_sensor_view_t e = view(40.0, BREATH_NTC_FAULT_NONE, 20);

    breath_safety_init(&st, &out);
    breath_safety_step(&st, &c, &e, NULL, true, true, 0, &out);
    breath_safety_step(&st, &c, &e, NULL, true, true, BREATH_NOT_WARMING_DEFICIT_US, &out);
    CHECK(st.fault == BREATH_FAULT_NOT_WARMING);
    breath_safety_init(&st, &out);
    c = view(80.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, false, 0, &out);
    CHECK(st.latched);
    c = view(39.0, BREATH_NTC_FAULT_NONE, 20);
    e = view(39.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, false, 100000000, &out);
    CHECK(!breath_safety_clear_ready(&st, &c, &e, 100000000 + BREATH_FAULT_CLEAR_COOL_US - 1));
    CHECK(breath_safety_clear_ready(&st, &c, &e, 100000000 + BREATH_FAULT_CLEAR_COOL_US));
    c = view(41.0, BREATH_NTC_FAULT_NONE, 20);
    breath_safety_step(&st, &c, &e, NULL, false, false, 200000000, &out);
    CHECK(!breath_safety_clear_ready(&st, &c, &e, 300000000));
    breath_safety_clear(&st);
    CHECK(!st.latched && st.fault == BREATH_FAULT_CODE_NONE);
}

int main(void)
{
    RUN(test_cutoffs);
    RUN(test_stale_and_sensor);
    RUN(test_failed_heater);
    RUN(test_welded_and_residual);
    RUN(test_not_warming_and_clear);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
