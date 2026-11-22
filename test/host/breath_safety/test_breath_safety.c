/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_safety.c.
 *
 * Contract under test: system contract 3 as simplified for hardware-backed protection. The software keeps sample
 * validity (raw open above 0xFFD, short at or below 0x14 through the real conversion), 100 ms staleness, table
 * bounds, the reference strap, the printer holds, and output readiness. Every generated fault is RAM only and
 * keeps its first cause. A sensor, staleness, or invalid-value fault latches only while enabled; while disabled it
 * is a current inhibit. A cold table bound, an invalid strap, OTA, and a printer hold inhibit without a latch.
 * Driver and owner readiness faults always latch. A latched fault refuses heat until it is cleared.
 *
 * Defect it detects: a raw bound that is off by one, a stale or faulted channel that still admits heat, a disabled
 * unit that latches a new sensor fault, an unlatched output-readiness failure, a printer hold that still permits
 * heat, or a second cause that replaces the first.
 *
 * Why no stronger test covers it: the ADC, the SSR, the bonded thermal cutoff, and the 1 ms ISR are not available
 * on the host. The thermal inputs here are converted samples, not a measured enclosure, and hardware covers the
 * thermal protection itself.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_sensor_logic.h"
#include "breath_safety.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _b = g_fail; fn(); printf("%s %s\n", g_fail == _b ? "ok  " : "FAIL", #fn); } while (0)

/** Builds one fresh usable channel view. */
static breath_sensor_view_t view(double c, uint32_t age_ms)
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

/** Builds one channel view from a converted sample, as the owner does. */
static breath_sensor_view_t view_from_sample(const breath_ntc_sample_t *sample, uint32_t age_ms)
{
    breath_sensor_view_t v; /* View under construction. */

    memset(&v, 0, sizeof(v));
    v.valid = sample->conservative_ok && sample->fault == BREATH_NTC_FAULT_NONE;
    v.raw_valid = sample->raw_valid;
    v.calibrated_valid = sample->conservative_ok;
    v.raw_c = sample->conservative_temperature_c;
    v.c = sample->conservative_temperature_c;
    v.guard_c = sample->conservative_temperature_c;
    v.age_ms = age_ms;
    v.fault = sample->fault;
    v.table_range = sample->table_range;
    return v;
}

/** Converts one raw sample through the real conversion path. */
static breath_ntc_sample_t convert(uint16_t raw, uint32_t mv)
{
    breath_adc_input_t in;   /* ADC input under construction. */
    breath_ntc_sample_t out; /* Converted sample. */

    memset(&in, 0, sizeof(in));
    in.channel = (uint8_t)BREATH_ADC_CHANNEL_CHAMBER;
    in.gpio = (uint8_t)BREATH_PIN_ADC_CHAMBER;
    in.read_ok = true;
    in.calibration_ok = true;
    in.raw_valid = true;
    in.raw = raw;
    in.mv_valid = true;
    in.mv = mv;
    in.reference_ohm = BREATH_NTC_REF_LOW_OHM;
    memset(&out, 0, sizeof(out));
    breath_ntc_convert(&in, &out);
    return out;
}

/** Runs one pass with both channels and the default readiness. */
static void pass(breath_safety_state_t *st, breath_safety_out_t *out, const breath_sensor_view_t *chamber,
                 const breath_sensor_view_t *element, bool enabled)
{
    breath_safety_inputs_t in; /* Inputs under construction. */

    memset(&in, 0, sizeof(in));
    in.chamber = chamber;
    in.element = element;
    in.enabled = enabled;
    in.strap_ok = true;
    in.driver_ok = true;
    in.owner_ok = true;
    breath_safety_step_ex(st, &in, 0u, out);
}

/** The raw bounds of contract 3 pass through the real conversion and then the admission. */
static void test_sensor_validity_admission(void)
{
    breath_safety_state_t st;
    breath_safety_out_t out;
    breath_ntc_sample_t raw;
    breath_sensor_view_t chamber;
    breath_sensor_view_t element = view(30.0, 20u);

    /* 4094 is open, 4093 is not. 20 is short, 21 is not. */
    raw = convert(4094u, 1600u);
    CHECK(raw.fault == BREATH_NTC_FAULT_OPEN);
    raw = convert(4093u, 1600u);
    CHECK(raw.fault == BREATH_NTC_FAULT_NONE);
    CHECK(raw.table_range == BREATH_TABLE_WITHIN);
    raw = convert(20u, 1600u);
    CHECK(raw.fault == BREATH_NTC_FAULT_SHORT);
    raw = convert(21u, 1600u);
    CHECK(raw.fault == BREATH_NTC_FAULT_NONE);

    /* The open sample latches sensor_open while enabled and refuses heat. */
    breath_safety_init(&st, &out);
    raw = convert(4094u, 1600u);
    chamber = view_from_sample(&raw, 20u);
    CHECK(!chamber.valid && chamber.fault == BREATH_NTC_FAULT_OPEN);
    pass(&st, &out, &chamber, &element, true);
    CHECK(out.latch_new && st.latched && st.fault == BREATH_FAULT_SENSOR_OPEN);
    CHECK(!out.heat_allowed && out.inhibit && out.inhibit_code == BREATH_INHIBIT_CODE_SENSOR);

    /* The short sample latches sensor_short. */
    breath_safety_init(&st, &out);
    raw = convert(20u, 1600u);
    chamber = view_from_sample(&raw, 20u);
    pass(&st, &out, &chamber, &element, true);
    CHECK(st.latched && st.fault == BREATH_FAULT_SENSOR_SHORT);

    /* A conversion error latches sensor_adc: mv above the supply makes the divider invalid. */
    breath_safety_init(&st, &out);
    raw = convert(2000u, 4000u);
    CHECK(raw.fault == BREATH_NTC_FAULT_CONVERSION_ERROR);
    chamber = view_from_sample(&raw, 20u);
    pass(&st, &out, &chamber, &element, true);
    CHECK(st.latched && st.fault == BREATH_FAULT_SENSOR_ADC);

    /* A non-finite value latches sensor_adc. */
    breath_safety_init(&st, &out);
    chamber = view(NAN, 20u);
    pass(&st, &out, &chamber, &element, true);
    CHECK(st.latched && st.fault == BREATH_FAULT_SENSOR_ADC);
    CHECK(!out.heat_allowed);

    /* 4093 and 21 pass the raw bounds and admit heat. */
    breath_safety_init(&st, &out);
    raw = convert(4093u, 1600u);
    chamber = view_from_sample(&raw, 20u);
    CHECK(chamber.valid);
    pass(&st, &out, &chamber, &element, true);
    CHECK(!st.latched && out.heat_allowed && !out.inhibit);
    raw = convert(21u, 1600u);
    chamber = view_from_sample(&raw, 20u);
    pass(&st, &out, &chamber, &element, true);
    CHECK(chamber.valid && out.heat_allowed);

    /* While disabled the same open fault is an inhibit only. */
    breath_safety_init(&st, &out);
    raw = convert(4094u, 1600u);
    chamber = view_from_sample(&raw, 20u);
    pass(&st, &out, &chamber, &element, false);
    CHECK(!st.latched && out.inhibit && out.inhibit_code == BREATH_INHIBIT_CODE_SENSOR);
    CHECK(!out.heat_allowed);

    /* An invalid strap inhibits without a latch and refuses heat. */
    breath_safety_init(&st, &out);
    {
        breath_safety_inputs_t in; /* Strap case inputs. */

        memset(&in, 0, sizeof(in));
        in.chamber = &element;
        in.element = &element;
        in.enabled = true;
        in.strap_ok = false;
        in.driver_ok = true;
        in.owner_ok = true;
        breath_safety_step_ex(&st, &in, 0u, &out);
    }
    CHECK(!st.latched && out.inhibit && out.inhibit_code == BREATH_INHIBIT_CODE_STRAP);
    CHECK(!out.heat_allowed);
}

/** Staleness latches stale while enabled and inhibits only while disabled. */
static void test_stale_boundary(void)
{
    breath_safety_state_t st;
    breath_safety_out_t out;
    breath_sensor_view_t chamber = view(30.0, 99u);
    breath_sensor_view_t element = view(30.0, 20u);

    breath_safety_init(&st, &out);
    pass(&st, &out, &chamber, &element, true);
    CHECK(!st.latched && out.heat_allowed);
    chamber = view(30.0, 100u);
    pass(&st, &out, &chamber, &element, true);
    CHECK(st.latched && st.fault == BREATH_FAULT_STALE);
    CHECK(!out.heat_allowed);

    breath_safety_init(&st, &out);
    pass(&st, &out, &chamber, &element, false);
    CHECK(!st.latched && out.inhibit && out.inhibit_code == BREATH_INHIBIT_CODE_SENSOR);
    CHECK(!out.heat_allowed);
}

/** A cold table bound inhibits without a latch; the hot bound latches sensor_adc. */
static void test_table_bounds(void)
{
    breath_safety_state_t st;
    breath_safety_out_t out;
    breath_sensor_view_t chamber = view(30.0, 20u);
    breath_sensor_view_t element = view(30.0, 20u);

    breath_safety_init(&st, &out);
    chamber.table_range = BREATH_TABLE_COLD_BOUND;
    pass(&st, &out, &chamber, &element, true);
    CHECK(!st.latched && out.inhibit && out.inhibit_code == BREATH_INHIBIT_CODE_SENSOR);
    CHECK(!out.heat_allowed);

    breath_safety_init(&st, &out);
    chamber = view(30.0, 20u);
    element.table_range = BREATH_TABLE_HOT_BOUND;
    pass(&st, &out, &chamber, &element, true);
    CHECK(st.latched && st.fault == BREATH_FAULT_SENSOR_ADC);
}

/** A bound printer holds heat through every printer interlock. An unbound unit does not inhibit. */
static void test_printer_holds(void)
{
    breath_safety_state_t st;
    breath_safety_out_t out;
    breath_sensor_view_t chamber = view(30.0, 20u);
    breath_sensor_view_t element = view(30.0, 20u);
    breath_safety_inputs_t in;
    breath_printer_view_t printer;

    memset(&printer, 0, sizeof(printer));
    printer.bound = true;
    printer.live = true;
    printer.meta = BREATH_META_OK;

    /* Unbound: no inhibit, heat admitted. */
    memset(&in, 0, sizeof(in));
    in.chamber = &chamber;
    in.element = &element;
    in.enabled = true;
    in.strap_ok = true;
    in.driver_ok = true;
    in.owner_ok = true;
    in.printer = &printer;
    printer.bound = false;
    breath_safety_init(&st, &out);
    breath_safety_step_ex(&st, &in, 0u, &out);
    CHECK(!out.inhibit && out.heat_allowed);

    printer.bound = true;
    printer.live = false;
    printer.bed.state = BREATH_FIELD_STALE;
    breath_safety_init(&st, &out);
    breath_safety_step_ex(&st, &in, 0u, &out);
    CHECK(!st.latched && out.inhibit && out.inhibit_code == BREATH_INHIBIT_CODE_STALE);
    CHECK(!out.heat_allowed);

    printer.bed.state = BREATH_FIELD_MISSING;
    breath_safety_init(&st, &out);
    breath_safety_step_ex(&st, &in, 0u, &out);
    CHECK(!st.latched && out.inhibit && out.inhibit_code == BREATH_INHIBIT_CODE_LINK);

    printer.live = true;
    printer.paused = true;
    breath_safety_init(&st, &out);
    breath_safety_step_ex(&st, &in, 0u, &out);
    CHECK(!st.latched && out.inhibit && out.inhibit_code == BREATH_INHIBIT_CODE_PAUSE);

    printer.paused = false;
    printer.error = true;
    breath_safety_init(&st, &out);
    breath_safety_step_ex(&st, &in, 0u, &out);
    CHECK(!st.latched && out.inhibit && out.inhibit_code == BREATH_INHIBIT_CODE_ERROR);
    CHECK(!out.heat_allowed);
}

/** Driver and owner readiness latch always; OTA inhibits only. */
static void test_readiness_and_ota(void)
{
    breath_safety_state_t st;
    breath_safety_out_t out;
    breath_sensor_view_t chamber = view(30.0, 20u);
    breath_sensor_view_t element = view(30.0, 20u);
    breath_safety_inputs_t in;

    memset(&in, 0, sizeof(in));
    in.chamber = &chamber;
    in.element = &element;
    in.enabled = false; /* The latch rules do not depend on the operator state. */
    in.strap_ok = true;
    in.driver_ok = true;
    in.owner_ok = true;

    breath_safety_init(&st, &out);
    in.ota_active = true;
    breath_safety_step_ex(&st, &in, 0u, &out);
    CHECK(!st.latched && out.inhibit && out.inhibit_code == BREATH_INHIBIT_CODE_UPDATE);
    CHECK(!out.heat_allowed);
    in.ota_active = false;

    breath_safety_init(&st, &out);
    in.driver_ok = false;
    breath_safety_step_ex(&st, &in, 0u, &out);
    CHECK(st.latched && st.fault == BREATH_FAULT_DRIVER && out.latch_new);
    CHECK(!out.heat_allowed && out.inhibit_code == BREATH_INHIBIT_CODE_TIMER);
    CHECK(!out.heat_allowed);
    in.driver_ok = true;

    breath_safety_init(&st, &out);
    in.owner_ok = false;
    breath_safety_step_ex(&st, &in, 0u, &out);
    CHECK(st.latched && st.fault == BREATH_FAULT_OWNER && out.latch_new);
}

/** A latch keeps its first cause and refuses heat until it is cleared. */
static void test_first_cause_and_clear(void)
{
    breath_safety_state_t st;
    breath_safety_out_t out;
    breath_sensor_view_t chamber = view(30.0, 20u);
    breath_sensor_view_t element = view(30.0, 20u);

    breath_safety_init(&st, &out);
    chamber = view(30.0, 100u); /* Stale first. */
    pass(&st, &out, &chamber, &element, true);
    CHECK(st.fault == BREATH_FAULT_STALE && out.latch_new);
    chamber.valid = false;
    chamber.calibrated_valid = false;
    chamber.c = NAN;
    chamber.guard_c = NAN;
    chamber.raw_c = NAN;
    pass(&st, &out, &chamber, &element, true); /* A later cause must not replace the first. */
    CHECK(st.fault == BREATH_FAULT_STALE && !out.latch_new);
    CHECK(!out.heat_allowed && out.fault == BREATH_FAULT_STALE);

    breath_safety_clear(&st);
    CHECK(!st.latched && st.fault == BREATH_FAULT_CODE_NONE);
    chamber.age_ms = 20u; /* Fresh but non-finite: the next first cause is the ADC value. */
    pass(&st, &out, &chamber, &element, true);
    CHECK(st.latched && st.fault == BREATH_FAULT_SENSOR_ADC && out.latch_new);
}

int main(void)
{
    RUN(test_sensor_validity_admission);
    RUN(test_stale_boundary);
    RUN(test_table_bounds);
    RUN(test_printer_holds);
    RUN(test_readiness_and_ota);
    RUN(test_first_cause_and_clear);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
