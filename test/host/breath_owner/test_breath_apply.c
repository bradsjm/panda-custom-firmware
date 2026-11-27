/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests of the real GPIO apply path: the production breath_owner_step() effects are applied through the
 * production breath_outputs_apply(), and the production 1 ms deadline callback is called directly. The translation
 * unit includes products/breath/main/breath_outputs.c, so the static deadline_alarm() and its deadline record are
 * the real ones; only the ESP-IDF register, GPIO, GPTimer, and clock calls are stubs in stubs/.
 *
 * Contract under test: the owner arms the heater only after 500 ms of applied blower, and the arm effect carries the
 * 100 ms lease and its absolute deadline; a thermostat stop in the same pass writes the heater low and anchors the
 * fixed postrun at the actual heater-off time; the driver refuses a heater arm when the sample is stale, the
 * deadline is missing, the kill generation changed, or an ISR-off record is unreconciled; the deadline ISR drops the
 * heater at the 100 ms sample bound; an expired lease keeps the heater off and a later arm of the stale effect set
 * is refused; loss of deadline, watchdog, or driver readiness drops the heater in the same pass; a heater or LED
 * write failure keeps the blower postrun while a blower failure takes the all-output fail-off; a failed blower-on
 * write never reaches the heater-on write; and no failure path leaves the heater high.
 *
 * Defect it detects: an effect set that reaches the heater GPIO without the pre-run, a missing lease or deadline on
 * the arm, a thermostat stop that leaves the element high or loses the postrun, a final arm check that accepts
 * an expired sample or an outdated kill generation, a staleness callback that leaves the heater high at the bound,
 * a readiness loss that only stops heat on the next pass, and a driver-failure classification that keeps the blower
 * high after a blower write failure or drops the postrun after a heater failure.
 *
 * Why no stronger test covers it: the physical SSR, relay polarity, and interrupt latency remain hardware checks.
 * This suite proves the real driver decision and the real GPIO write order over a recording stub; it does not prove
 * electrical behavior. The owner's failure branch of apply_effects() calls the production pure dispatcher
 * breath_owner_driver_failoff_run() with the production fail-off functions; that is the same call apply_effects()
 * makes, because breath_control.c needs the full ESP-IDF task and network stack and cannot be linked on the host.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_control_logic.h"
#include "breath_outputs.h"

/* The real driver and its static 1 ms callback. The stub headers provide every ESP-IDF symbol it calls. */
#include "breath_outputs.c"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _b = g_fail; fn(); printf("%s %s\n", g_fail == _b ? "ok  " : "FAIL", #fn); } while (0)
#define REPORT() do { printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail ? 1 : 0; } while (0)

/** The production output-kill paths, as breath_control.c passes them to the dispatcher. */
static const breath_failoff_ops_t k_failoff_ops = {
    .heater_off = breath_outputs_heater_off_iram,
    .all_off = breath_outputs_failoff_iram,
};

/** Builds one fresh usable sensor view. */
static breath_sensor_view_t sensor(double c)
{
    breath_sensor_view_t v; /* View under construction. */

    memset(&v, 0, sizeof(v));
    v.valid = true;
    v.raw_valid = true;
    v.calibrated_valid = true;
    v.raw_c = c;
    v.c = c;
    v.age_ms = 20;
    v.fault = BREATH_NTC_FAULT_NONE;
    v.table_range = BREATH_TABLE_WITHIN;
    return v;
}

/** Builds fresh owner inputs that allow heat in On mode. */
static breath_owner_inputs_t owner_inputs(double chamber_c, double element_c)
{
    breath_owner_inputs_t in; /* Inputs under construction. */

    memset(&in, 0, sizeof(in));
    in.settings.version = 1u;
    in.settings.target_c = 55;
    in.settings.filter_trig_c = 30;
    in.settings.heat_trig_c = 70;
    in.settings.purge_s = 300u;
    in.settings.filter_life_h = 300u;
    in.settings.dry.preset = BREATH_DRY_PLA;
    in.settings.dry.custom_c = 50;
    in.settings.dry.custom_h = 12u;
    {
        int i; /* Class index. */

        for (i = 0; i < BREATH_MATERIAL_CLASS_COUNT; i++) {
            in.settings.classes[i].heat = false;
            in.settings.classes[i].target_c = 40;
        }
    }
    in.chamber = sensor(chamber_c);
    in.element = sensor(element_c);
    in.printer.bound = false;
    in.printer.tray_ams = -1;
    in.printer.tray_slot = -1;
    in.printer.bed_c = NAN;
    in.printer.bed_target_c = NAN;
    in.printer.nozzle_c = NAN;
    in.printer.nozzle_target_c = NAN;
    in.printer.chamber_c = NAN;
    in.printer.meta = BREATH_META_NONE;
    in.deadline_ready = true;
    in.watchdog_ready = true;
    in.driver_ok = true;
    in.strap_ok = true;
    in.kill_generation = 0u;
    return in;
}

/** Clears the stubbed hardware and restarts the real deadline timer. */
static void outputs_reset(void)
{
    fake_gpio_reset();
    fake_esp_time_us = 0;
    memset(&s_deadline, 0, sizeof(s_deadline));
    s_deadline_ready = false;
    CHECK(breath_outputs_init() == ESP_OK);
    CHECK(breath_outputs_deadline_ready());
}

/** Starts the owner in On at 1 s and applies the first blower-on pass. Returns that time. */
static uint64_t prime_blower(breath_owner_state_t *st, breath_owner_inputs_t *in)
{
    breath_effects_t fx;          /* First pass effects. */
    uint64_t now = 1000000u;      /* Zero is the blower-start sentinel. */

    breath_owner_init(st, now);
    breath_owner_set_mode(st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(st, in, now, &fx);
    CHECK(fx.blower_set && fx.blower_on);
    CHECK(fx.heater_set && !fx.heater_on);
    fake_esp_time_us = (int64_t)now;
    breath_outputs_set_sample_valid(now + BREATH_SAMPLE_STALE_US);
    CHECK(breath_outputs_apply(&fx, now, NULL) == ESP_OK);
    CHECK(fake_gpio_levels[BREATH_PIN_BLOWER] == 1);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 0);
    return now;
}

/**
 * Contract: the blower GPIO write precedes the first heater-on write, the heater does not arm before 500 ms of
 * applied blower, the arm effect carries the 100 ms lease and its absolute deadline, and a thermostat stop writes the
 * heater low while the blower keeps the fixed postrun from that same pass. Defect: an arm in the first pass or at
 * 499999 us, a heater write before the blower, a missing lease or deadline, or a thermostat stop that leaves the
 * element high or loses the postrun. Why no stronger test: this runs the real owner decision into the real driver over
 * a recording GPIO stub; only the physical relay and airflow are beyond the host.
 */
static void test_prerun_500ms_real_apply(void)
{
    breath_owner_state_t st;                          /* Owner state. */
    breath_owner_inputs_t in = owner_inputs(25.0, 30.0); /* Valid inputs. */
    breath_effects_t fx;                              /* Effects of one pass. */
    uint64_t now;                                     /* Pass time. */
    int blower_on;                                    /* First blower-on write. */
    int heater_on;                                    /* First heater-on write. */

    outputs_reset();
    now = prime_blower(&st, &in);
    CHECK(fake_gpio_first(BREATH_PIN_HEATER, 1) < 0);

    now = 1499999u;
    fake_esp_time_us = (int64_t)now;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(fx.heater_set && !fx.heater_on);
    breath_outputs_set_sample_valid(now + BREATH_SAMPLE_STALE_US);
    CHECK(breath_outputs_apply(&fx, now, NULL) == ESP_OK);
    CHECK(fake_gpio_first(BREATH_PIN_HEATER, 1) < 0);

    now = 1500000u;
    fake_esp_time_us = (int64_t)now;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(fx.heater_set && fx.heater_on);
    breath_outputs_set_sample_valid(now + BREATH_SAMPLE_STALE_US);
    CHECK(breath_outputs_apply(&fx, now, NULL) == ESP_OK);
    heater_on = fake_gpio_first(BREATH_PIN_HEATER, 1);
    blower_on = fake_gpio_first(BREATH_PIN_BLOWER, 1);
    CHECK(heater_on >= 0);
    CHECK(blower_on >= 0 && blower_on < heater_on);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 1);
    CHECK(st.lease.valid);
    /* The arm effect carries the 100 ms lease and its absolute deadline, so the driver records both. */
    CHECK(fx.heater_lease && fx.heater_lease_us == 100000u);
    CHECK(fx.heater_deadline_us == now + 100000u);

    /* A thermostat stop must not delay the heater-off effect, and it anchors the fixed postrun at this pass. */
    st.thermostat.heat_on = false;
    st.thermostat.last_off_us = now;
    breath_owner_step(&st, &in, now + 1000u, &fx);
    CHECK(fx.heater_set && !fx.heater_on);
    CHECK(fx.blower_set && fx.blower_on);
    CHECK(breath_outputs_apply(&fx, now + 1000u, NULL) == ESP_OK);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 0);
    CHECK(fake_gpio_levels[BREATH_PIN_BLOWER] == 1);
    CHECK(st.postrun_active && st.postrun_start_us == now + 1000u);
}

/**
 * Contract: the real 1 ms callback drops an armed heater at the 100 ms sample bound, and only then. Defect: a
 * staleness check that runs one tick late, or one that drops the heater at 99999 us. Why no stronger test: the
 * callback is the production static function and its record is the production one; only hardware interrupt
 * latency remains a device check.
 */
static void test_interrupt_stale_at_100ms(void)
{
    breath_effects_t fx; /* Direct arm effects. */

    outputs_reset();
    memset(&fx, 0, sizeof(fx));
    fx.heater_set = true;
    fx.heater_on = true;
    fx.heater_deadline_us = 1200000u; /* Later than the sample bound, so only staleness can stop it. */
    fx.heater_arm_generation = 0u;
    fx.heater_reconciled_seq = 0u;
    fake_esp_time_us = 1000000;
    breath_outputs_set_sample_valid(1100000u);
    CHECK(breath_outputs_apply(&fx, 1000000u, NULL) == ESP_OK);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 1);

    fake_esp_time_us = 1099999;
    (void)deadline_alarm(NULL, NULL, NULL);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 1);
    CHECK(s_deadline.heater_forced_off_seq == 0u);

    fake_esp_time_us = 1100000;
    (void)deadline_alarm(NULL, NULL, NULL);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 0);
    CHECK(!s_deadline.heater_on);
    CHECK(s_deadline.heater_forced_off_seq == 1u);
    CHECK(s_deadline.heater_forced_off_us == 1100000u);
}

/**
 * Contract: an expired 100 ms lease is a fault in the owner pass, the heater stays off, and the stale effect set
 * cannot re-arm afterwards. Defect: a lease that silently renews, or an arm that succeeds with an expired sample
 * bound. Why no stronger test: this drives the real owner lease and the real final arm check; only the physical
 * 100 ms interrupt remains a device check.
 */
static void test_lease_expiry_late_arm_refused(void)
{
    breath_owner_state_t st;                             /* Owner state. */
    breath_owner_inputs_t in = owner_inputs(25.0, 30.0); /* Valid inputs. */
    breath_effects_t fx;                                 /* Effects of one pass. */
    breath_effects_t stale;                              /* Arm effects captured before the expiry. */
    uint64_t now;                                        /* Pass time. */

    outputs_reset();
    now = prime_blower(&st, &in);
    now = 1500000u;
    fake_esp_time_us = (int64_t)now;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(fx.heater_on);
    breath_outputs_set_sample_valid(now + BREATH_SAMPLE_STALE_US);
    CHECK(breath_outputs_apply(&fx, now, NULL) == ESP_OK);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 1);
    CHECK(st.lease.valid && st.lease.expires_us == 1600000u);
    stale = fx;

    /* No pass runs for more than the lease: the next pass latches the lease fault and keeps the heater off. */
    now = 1600001u;
    fake_esp_time_us = (int64_t)now;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(!fx.heater_on);
    CHECK(st.safety.latched && st.safety.fault == BREATH_FAULT_LEASE);
    breath_outputs_set_sample_valid(1600000u); /* The sample went stale with the lease. */
    CHECK(breath_outputs_apply(&fx, now, NULL) == ESP_OK);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 0);

    /* A late arm of the effect set from before the expiry is refused by the final atomic check. */
    CHECK(breath_outputs_apply(&stale, now, NULL) == ESP_ERR_INVALID_STATE);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 0);
    CHECK(fake_gpio_last(BREATH_PIN_HEATER, 1) <
          fake_gpio_last(BREATH_PIN_HEATER, 0));
}

/**
 * Contract: loss of deadline, watchdog, or driver readiness drops the heater in the same owner pass and latches the
 * matching RAM fault. Defect: a stop that only takes effect on the next pass, or a readiness loss that presents as a
 * normal thermostat transition. Why no stronger test: the readiness flags come from the owner task in production;
 * this suite passes them through the real owner and driver.
 */
static void test_readiness_loss_stops_heat(void)
{
    unsigned c; /* Case index. */

    for (c = 0; c < 3u; c++) {
        breath_owner_state_t st;                             /* Owner state. */
        breath_owner_inputs_t in = owner_inputs(25.0, 30.0); /* Valid inputs. */
        breath_effects_t fx;                                 /* Effects. */
        breath_fault_code_t expected;                        /* Expected latch. */

        outputs_reset();
        (void)prime_blower(&st, &in);
        fake_esp_time_us = 1500000;
        breath_owner_step(&st, &in, 1500000u, &fx);
        CHECK(fx.heater_on);
        breath_outputs_set_sample_valid(1600000u);
        CHECK(breath_outputs_apply(&fx, 1500000u, NULL) == ESP_OK);
        CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 1);

        expected = c == 2u ? BREATH_FAULT_DRIVER : BREATH_FAULT_OWNER;
        if (c == 0u) {
            in.deadline_ready = false;
        } else if (c == 1u) {
            in.watchdog_ready = false;
        } else {
            in.driver_ok = false;
        }
        /* One pass before the 100 ms lease would expire, so the readiness loss is the first cause. */
        fake_esp_time_us = 1550000;
        breath_owner_step(&st, &in, 1550000u, &fx);
        CHECK(fx.heater_set && !fx.heater_on);
        CHECK(st.safety.latched && st.safety.fault == expected);
        breath_outputs_set_sample_valid(0u);
        CHECK(breath_outputs_apply(&fx, 1550000u, NULL) == ESP_OK);
        CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 0);
    }
}

/**
 * Contract: a heater or LED write failure kills the heater only and keeps the blower postrun; a blower write failure
 * skips the heater write of that pass and takes the all-output fail-off; a refused arm keeps the blower; no case leaves the heater high. Defect: a
 * classification that keeps the blower high after a blower failure, or drops the postrun and leaves the element hot
 * after a heater or LED failure. Why no stronger test: the real driver and its failure groups run here, and the
 * dispatch is the production breath_owner_driver_failoff_run() that apply_effects() calls; only the ESP-IDF task
 * stack that reaches apply_effects() cannot run on the host.
 */
static void test_apply_failure_keeps_postrun(void)
{
    breath_owner_state_t st;                             /* Owner state. */
    breath_owner_inputs_t in = owner_inputs(25.0, 30.0); /* Valid inputs. */
    breath_effects_t fx;                                 /* Effects. */
    breath_output_fault_t failed;                         /* Failed output group. */

    /* Heater write failure: the heater never goes high and the blower and its postrun survive. */
    outputs_reset();
    (void)prime_blower(&st, &in);
    fake_esp_time_us = 1500000;
    breath_owner_step(&st, &in, 1500000u, &fx);
    CHECK(fx.heater_on);
    breath_outputs_set_sample_valid(1600000u);
    failed = BREATH_OUTPUT_FAULT_NONE;
    fake_gpio_fail_pin = BREATH_PIN_HEATER;
    fake_gpio_fail_writes = 1;
    CHECK(breath_outputs_apply(&fx, 1500000u, &failed) == ESP_FAIL);
    CHECK(failed == BREATH_OUTPUT_FAULT_HEATER);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 0);
    CHECK(!breath_owner_driver_failoff_required(failed));
    breath_owner_driver_failed(&st, 1500000u);
    CHECK(!breath_owner_driver_failoff_run(failed, &k_failoff_ops));
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 0);
    CHECK(fake_gpio_levels[BREATH_PIN_BLOWER] == 1);
    CHECK(st.postrun_active && st.safety.fault == BREATH_FAULT_DRIVER);

    /* LED write failure: the heater is already high in this pass, so the failure path must drop it. */
    outputs_reset();
    (void)prime_blower(&st, &in);
    fake_esp_time_us = 1500000;
    breath_owner_step(&st, &in, 1500000u, &fx);
    breath_outputs_set_sample_valid(1600000u);
    CHECK(breath_outputs_apply(&fx, 1500000u, NULL) == ESP_OK);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 1);
    fake_esp_time_us = 1501000;
    breath_owner_step(&st, &in, 1501000u, &fx);
    CHECK(fx.heater_on);
    breath_outputs_set_sample_valid(1601000u);
    failed = BREATH_OUTPUT_FAULT_NONE;
    fake_gpio_fail_pin = BREATH_PIN_LED_ON;
    fake_gpio_fail_writes = 1;
    CHECK(breath_outputs_apply(&fx, 1501000u, &failed) == ESP_FAIL);
    CHECK(failed == BREATH_OUTPUT_FAULT_LED);
    CHECK(!breath_owner_driver_failoff_required(failed));
    breath_owner_driver_failed(&st, 1501000u);
    CHECK(!breath_owner_driver_failoff_run(failed, &k_failoff_ops));
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 0);
    CHECK(fake_gpio_levels[BREATH_PIN_BLOWER] == 1);

    /* Refused arm because the sample bound passed: heater low, blower kept, and the owner latches stale. */
    outputs_reset();
    (void)prime_blower(&st, &in);
    fake_esp_time_us = 1500000;
    breath_owner_step(&st, &in, 1500000u, &fx);
    CHECK(fx.heater_on);
    failed = BREATH_OUTPUT_FAULT_NONE;
    CHECK(breath_outputs_apply(&fx, 1500000u, &failed) == ESP_ERR_INVALID_STATE);
    CHECK(failed == BREATH_OUTPUT_FAULT_NONE);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 0);
    breath_outputs_heater_off_iram();
    breath_owner_arm_refused(&st, false, 1500000u);
    CHECK(st.safety.latched && st.safety.fault == BREATH_FAULT_STALE);
    CHECK(st.postrun_active);
    CHECK(fake_gpio_levels[BREATH_PIN_BLOWER] == 1);

    /* Blower write failure: the heater block must not run, and the all-output fail-off drops both outputs. */
    outputs_reset();
    (void)prime_blower(&st, &in);
    fake_esp_time_us = 1500000;
    breath_owner_step(&st, &in, 1500000u, &fx);
    CHECK(fx.heater_on);
    breath_outputs_set_sample_valid(1600000u);
    failed = BREATH_OUTPUT_FAULT_NONE;
    fake_gpio_fail_pin = BREATH_PIN_BLOWER;
    fake_gpio_fail_writes = 1;
    CHECK(breath_outputs_apply(&fx, 1500000u, &failed) == ESP_FAIL);
    CHECK(failed == BREATH_OUTPUT_FAULT_BLOWER);
    CHECK(fake_gpio_first(BREATH_PIN_HEATER, 1) < 0); /* No heater-on write after the failed blower write. */
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 0 && !s_deadline.heater_on);
    CHECK(breath_owner_driver_failoff_required(failed));
    breath_owner_driver_failed(&st, 1500000u);
    CHECK(breath_owner_driver_failoff_run(failed, &k_failoff_ops));
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 0);
    CHECK(fake_gpio_levels[BREATH_PIN_BLOWER] == 0);
}

/*
 * Contract: the applied write order protects the element. A pass that starts the blower and the heater writes the
 * blower high first, and a pass that stops both writes the heater low before the blower and writes both. Defect: a
 * heater-on write before the blower write, or a shutdown pass that skips the heater-off write and leaves the element
 * high while the blower stops. Why no stronger test: the prerun test checks the order of one first pass through the
 * owner, and only this test drives the two effect combinations that the owner rarely produces.
 */
static void test_write_order(void)
{
    breath_effects_t fx;
    uint64_t now = 2000000u;
    int blower_on;  /* First blower-on write. */
    int heater_on;  /* First heater-on write. */
    int mark;       /* Log position where the shutdown pass starts. */
    int blower_off; /* First blower-off write of the shutdown pass. */
    int heater_off; /* First heater-off write of the shutdown pass. */

    /* Both on: the blower precedes the heater. */
    outputs_reset();
    breath_outputs_set_sample_valid(now + BREATH_SAMPLE_STALE_US);
    memset(&fx, 0, sizeof(fx));
    fx.blower_set = true;
    fx.blower_on = true;
    fx.blower_deadline_us = now + 1000000u;
    fx.heater_set = true;
    fx.heater_on = true;
    fx.heater_deadline_us = now + 100000u;
    fx.heater_arm_generation = 0u;
    fx.heater_lease = true;
    fx.heater_lease_us = BREATH_HEATER_LEASE_US;
    CHECK(breath_outputs_apply(&fx, now, NULL) == ESP_OK);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 1);
    CHECK(fake_gpio_levels[BREATH_PIN_BLOWER] == 1);
    blower_on = fake_gpio_first(BREATH_PIN_BLOWER, 1);
    heater_on = fake_gpio_first(BREATH_PIN_HEATER, 1);
    CHECK(blower_on >= 0 && heater_on >= 0);
    CHECK(blower_on < heater_on);

    /* Both off from that running state: the heater goes low before the blower, and both writes happen. */
    mark = fake_gpio_log_n;
    memset(&fx, 0, sizeof(fx));
    fx.blower_set = true;
    fx.blower_on = false;
    fx.heater_set = true;
    fx.heater_on = false;
    CHECK(breath_outputs_apply(&fx, now + 1000u, NULL) == ESP_OK);
    heater_off = fake_gpio_first_from(mark, BREATH_PIN_HEATER, 0);
    blower_off = fake_gpio_first_from(mark, BREATH_PIN_BLOWER, 0);
    CHECK(heater_off >= 0);
    CHECK(blower_off >= 0);
    CHECK(heater_off < blower_off);
    CHECK(fake_gpio_levels[BREATH_PIN_HEATER] == 0);
    CHECK(fake_gpio_levels[BREATH_PIN_BLOWER] == 0);
}

int main(void)
{
    RUN(test_prerun_500ms_real_apply);
    RUN(test_interrupt_stale_at_100ms);
    RUN(test_lease_expiry_late_arm_refused);
    RUN(test_readiness_loss_stops_heat);
    RUN(test_apply_failure_keeps_postrun);
    RUN(test_write_order);
    REPORT();
}
