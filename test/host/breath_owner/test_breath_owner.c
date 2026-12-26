/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for the Breath owner pass, the fixed blower postrun, the 100 ms heater lease, and the ISR record
 * reconciliation (products/breath/main/breath_control_logic.c, breath_owner_* and breath_lease_*).
 *
 * Contract under test: the simplified owner of system contract 2 and 3. The owner starts in Auto and enabled. Auto
 * heats only with a live active print and five healthy seconds of fresh data. A mode request honors its enable
 * value. The heater arms only with a valid lease after the blower pre-run (the 500 ms boundary is asserted in
 * test_breath_apply.c, test_prerun_500ms_real_apply). The blower runs for heat, for
 * filter demand, and for a fixed 60 s after the actual heater-off time. Faults are RAM only, hold their first
 * cause, and need Off before the next operation; Off clears them and keeps the selected mode and the running
 * postrun. Leaving Dry cancels its timer: a retained deadline can cut off the next mode's lease. Only the owner
 * combines mode changes with lease renewal. There is no software thermal limit, no session cap, and no fault persistence.
 *
 * Defect it detects: a postrun that changes with temperature or does not
 * anchor at the real heater-off time, an Off that loses the selected mode or fails to clear the latch, a mode
 * request that forces enabled, a printer hold that still heats, and a probe output command that still reaches the
 * owner.
 *
 * Why no stronger test covers it: the 1 ms GPTimer, the GPIO registers, and the physical SSR cannot run on the
 * host. This suite proves the pure decision and its ordering; interrupt latency and the bonded thermal cutoff
 * remain hardware checks.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_control_logic.h"

#include "test.h"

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

/** Builds one unusable sensor view with a conversion fault. */
static breath_sensor_view_t sensor_fault(breath_ntc_fault_t fault)
{
    breath_sensor_view_t v; /* View under construction. */

    memset(&v, 0, sizeof(v));
    v.age_ms = 20;
    v.fault = fault;
    v.table_range = BREATH_TABLE_UNKNOWN;
    return v;
}

/** Builds the owner inputs with the ABS class enabled and no printer. */
static breath_owner_inputs_t inputs(double chamber_c, double element_c)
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
        in.settings.classes[BREATH_CLASS_ABS].heat = true;
        in.settings.classes[BREATH_CLASS_ABS].target_c = 45;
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
    in.kill_generation = 1u;
    return in;
}

/** Adds a live ABS print with a hot bed to the inputs. */
static void add_abs_print(breath_owner_inputs_t *in)
{
    in->printer.bound = true;
    in->printer.live = true;
    in->printer.job_active = true;
    in->printer.job_gen = 5u;
    in->printer.bed_c = 80.0f;
    in->printer.meta = BREATH_META_OK;
    strcpy(in->printer.material, "ABS");
    in->printer.phase.state = BREATH_FIELD_FRESH;
    in->printer.bed.state = BREATH_FIELD_FRESH;
    in->printer.tray.state = BREATH_FIELD_FRESH;
    in->printer.material_field.state = BREATH_FIELD_FRESH;
}

/** Applies the heater and blower effects to a simulated output level set. */
static void apply(const breath_effects_t *fx, bool *heater, bool *blower)
{
    if (fx->heater_set) {
        *heater = fx->heater_on;
    }
    if (fx->blower_set) {
        *blower = fx->blower_on;
    }
}

/** A stalled owner loses the lease at 100 ms and the owner pass latches the lease fault. */
/*
 * Contract: one heat-admission envelope. safety_out.heat_allowed is the only safety predicate of the lease and the
 * heater, so an invalid strap or a cold table bound cancels the lease and drops the heater in the same pass. Defect: a
 * second admission copy in the owner that keeps the lease while safety refuses heat, or a strap and table cause that
 * the safety unit reports but the owner ignores. Why no stronger test: the safety suite checks the predicate alone,
 * and the prerun test uses a healthy input set, so only this test ties the causes to the applied heater and lease.
 */
static void test_heat_envelope_causes(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u; /* Start at 1 s: zero is the blower-start sentinel. */

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater && st.lease.valid && st.safety_out.heat_allowed);

    in.strap_ok = false;
    breath_owner_step(&st, &in, now + 1000u, &fx);
    CHECK(fx.heater_set && !fx.heater_on);
    CHECK(!st.lease.valid && !st.safety_out.heat_allowed);
    CHECK(st.safety_out.inhibit && st.safety_out.inhibit_code == BREATH_INHIBIT_CODE_STRAP);

    /* The refused pass stopped the blower and the thermostat dwell, so both come back before the heater returns. */
    in.strap_ok = true;
    now += 2000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.safety_out.heat_allowed);
    now += 2000000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);

    in.element.table_range = BREATH_TABLE_COLD_BOUND;
    breath_owner_step(&st, &in, now + 1000u, &fx);
    CHECK(fx.heater_set && !fx.heater_on);
    CHECK(!st.lease.valid && !st.safety_out.heat_allowed);
    CHECK(st.safety_out.inhibit && st.safety_out.inhibit_code == BREATH_INHIBIT_CODE_SENSOR);
    (void)blower;
}

static void test_stalled_lease(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);
    CHECK(st.lease.expires_us == now + 100000u);
    CHECK(!breath_lease_expired(&st.lease, now + 99999u));
    CHECK(breath_lease_expired(&st.lease, now + 100000u));

    /* The owner did not run for 100 ms. The next pass sees the expiry, turns heat off, and latches a fault. */
    now += 100000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    CHECK(fx.heater_set && !fx.heater_on);
    CHECK(st.safety.latched);
    CHECK(st.safety.fault == BREATH_FAULT_LEASE);
    CHECK(st.op == BREATH_OP_FAULT);
    CHECK(st.postrun_active && st.postrun_start_us == now);
    /* A latched fault refuses every later arm. */
    now += 1000000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
}

/** A late ISR-off record is reconciled at its own time and is never overwritten by a renewed arm. */
static void test_isr_record(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);
    CHECK(fx.heater_reconciled_seq == 0u);

    /* The ISR drove the heater low 5 ms after this point. The next pass, 20 ms after it, must consume the record and
     * refuse heat. The off time differs from the pass time, so the anchor shows which one the owner used. */
    in.isr_off_seq = 1u;
    in.isr_off_us = now + 5000u;
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    CHECK(blower);
    CHECK(st.safety.latched);
    CHECK(st.safety.fault == BREATH_FAULT_STALE);
    CHECK(st.op == BREATH_OP_FAULT);
    CHECK(st.postrun_active && st.postrun_start_us == 1505000u); /* Anchored at the physical off time. */
    /* A later pass without a new record must not re-arm and must not clear the latch. */
    in.isr_off_seq = 0u;
    in.isr_off_us = 0u;
    now += 200000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    CHECK(st.safety.latched);
    CHECK(st.safety.fault == BREATH_FAULT_STALE);
}

/**
 * A bound printer resumes eligible demand only after five seconds of continuously healthy data. The 60 s report-age
 * boundary itself is the adapter's (proven in the native suite); this test drives the resulting live flag.
 */
static void test_report_age_60s_reconnect_5s(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u;
    uint64_t live_us;

    add_abs_print(&in);
    in.printer.meta = BREATH_META_MISSING; /* Filter-only material, so the healthy period is the only gate. */
    in.printer.material[0] = '\0';
    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    CHECK(!blower); /* Heat is not wanted yet, so the blower has not started. */
    CHECK(st.healthy_running && st.healthy_since_us == now);
    live_us = now;

    now = live_us + 4999999u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    now = live_us + 5000000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(blower); /* Heat is wanted now; the blower pre-run starts. */
    CHECK(!heater);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);

    /* A link loss resets the healthy period. The running postrun keeps the blower applied. */
    in.printer.live = false;
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater && !st.healthy_running);
    in.printer.live = true;
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater && st.healthy_running);
    live_us = now;
    now = live_us + 4999999u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    now = live_us + 5000000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater); /* The blower already ran during the postrun, so the pre-run is satisfied. */
}

/** Probe output commands are refused; the probe JSON stays read-only. */
/** Finding S7: an explicit On or Dry start clears the recovered printer error block; Auto still needs rearm. */
static void test_explicit_start_clears_job_block(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    uint64_t now = 1000000u;

    add_abs_print(&in);
    in.printer.error = true;
    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_AUTO, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.policy.job_error_block);
    /* The printer recovers, but Auto stays behind the job-specific error block until rearm. */
    in.printer.error = false;
    breath_owner_step(&st, &in, now + 1000u, &fx);
    CHECK(st.policy_out.reason == BREATH_REASON_REARM);
    CHECK(st.policy_out.demand != BREATH_DEMAND_HEAT);
    /* An explicit On start is a fresh operator choice and clears the block. */
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now + 2000u);
    CHECK(!st.policy.job_error_block);
    breath_owner_step(&st, &in, now + 2000u, &fx);
    CHECK(st.policy_out.demand == BREATH_DEMAND_HEAT && st.policy_out.reason == BREATH_REASON_RISING);

    /* Dry: the explicit drying start clears the block of the same recovered printer. */
    in.printer.error = true;
    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_AUTO, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.policy.job_error_block);
    in.printer.error = false;
    breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, now + 1000u);
    CHECK(breath_owner_drying_start(&st, 6u, now + 1000u));
    breath_owner_step(&st, &in, now + 1000u, &fx);
    CHECK(st.policy_out.demand == BREATH_DEMAND_HEAT);
}

/** Finding F5: an arm refusal kills the heater only and keeps the postrun; a driver fault latches. */
static void test_arm_refused(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater && blower);
    breath_owner_arm_refused(&st, false, now + 1000u);
    CHECK(!st.heater_cmd && !st.lease.valid);
    CHECK(st.safety.latched && st.safety.fault == BREATH_FAULT_STALE);
    CHECK(st.postrun_active && st.postrun_start_us == now + 1000u);
    breath_owner_step(&st, &in, now + 2000u, &fx);
    apply(&fx, &heater, &blower);
    CHECK(fx.blower_set && blower); /* The refused arm did not grow into a blower stop. */

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    breath_owner_arm_refused(&st, true, now + 1000u); /* An OTA kill is not a fault. */
    CHECK(!st.safety.latched);
    CHECK(st.postrun_active && !st.lease.valid);
}

/** Finding S4: a driver failure keeps the postrun airflow; only a blower failure needs the all-output fail-off. */
static void test_driver_fault_keeps_cooling(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater && blower);
    breath_owner_driver_failed(&st, now + 1000u);
    CHECK(st.safety.latched && st.safety.fault == BREATH_FAULT_DRIVER);
    CHECK(st.postrun_active && st.postrun_start_us == now + 1000u);
    breath_owner_step(&st, &in, now + 2000u, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    CHECK(fx.blower_set && blower); /* A heater or LED driver failure keeps the postrun airflow. */
    CHECK(breath_owner_driver_failoff_required(BREATH_OUTPUT_FAULT_BLOWER));
    CHECK(!breath_owner_driver_failoff_required(BREATH_OUTPUT_FAULT_HEATER));
    CHECK(!breath_owner_driver_failoff_required(BREATH_OUTPUT_FAULT_LED));
    CHECK(breath_owner_driver_failoff_required(BREATH_OUTPUT_FAULT_NONE)); /* Unknown: fail safe. */
}

/** Finding F6: removing the binding stops On/Dry until an explicit new start. */
static void test_binding_removed(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u;

    in.printer.bound = true;
    in.printer.live = true;
    in.printer.job_active = true;
    in.printer.meta = BREATH_META_MISSING;
    in.printer.bed.state = BREATH_FIELD_FRESH;
    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, now);
    CHECK(breath_owner_drying_start(&st, 12u, now));
    breath_owner_step(&st, &in, now, &fx); /* The healthy period starts with the live print. */
    now += 5000000u;
    breath_owner_step(&st, &in, now, &fx); /* Heat is wanted; the blower pre-run starts. */
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);

    in.printer.bound = false;
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    CHECK(blower); /* The binding removal is a heater-off transition: the fixed postrun runs. */
    CHECK(st.binding_block);
    CHECK(!st.policy.dry_running); /* The binding removal cancels the drying timer. */
    now += 5000000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater); /* No silent transition to standalone heating. */

    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    CHECK(!st.binding_block);
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater); /* The pre-run completed before the removal, so the new start arms at once. */
}

/** Finding F7: a warning or a Failed phase reaches the same heater interlock as the error flag. */
static void test_printer_error_fold(void)
{
    CHECK(!breath_printer_interlock_error(false, false, false));
    CHECK(breath_printer_interlock_error(true, false, false));
    CHECK(breath_printer_interlock_error(false, true, false));
    CHECK(breath_printer_interlock_error(false, false, true));
}

/** Finding F11: OTA cancels On, Dry, and Auto; a failed upload never resumes heat. */
static void test_ota_failure_stays_off(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u;
    unsigned i;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, now);
    CHECK(breath_owner_drying_start(&st, 12u, now));
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);

    in.ota_active = true;
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    CHECK(!st.enabled && !st.policy.dry_running);
    CHECK(st.postrun_active && st.postrun_start_us == now);
    in.ota_active = false;
    for (i = 0; i < 10u; i++) {
        now += 20000u;
        breath_owner_step(&st, &in, now, &fx);
        apply(&fx, &heater, &blower);
        CHECK(!heater); /* A failed upload does not resume forced heat. */
    }

    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    CHECK(st.enabled);
    now += 2000000u; /* The thermostat minimum off interval after the OTA stop. */
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);

    /* After an OTA cancel the unit is off; a plain Auto start enables Auto, and a job error block still holds. */
    add_abs_print(&in);
    in.printer.error = true;
    breath_owner_set_mode(&st, BREATH_MODE_AUTO, true, false, now);
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.policy.job_error_block);
    in.printer.error = false;
    in.ota_active = true;
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(!st.enabled);
    in.ota_active = false;
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(!st.enabled);
    breath_owner_set_mode(&st, BREATH_MODE_AUTO, true, false, now);
    CHECK(st.enabled && st.selected == BREATH_MODE_AUTO);
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.policy_out.reason == BREATH_REASON_REARM);
    CHECK(st.policy_out.demand != BREATH_DEMAND_HEAT);
    /* The panel Power path also enables after the OTA cancel. */
    breath_owner_set_enabled(&st, false, false, now);
    breath_owner_set_enabled(&st, true, false, now);
    CHECK(st.enabled);
}

/** Finding F12: a repeated drying start keeps the original deadlines. */
static void test_dry_start_idempotent(void)
{
    breath_owner_state_t st;
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, now);
    CHECK(!breath_owner_drying_start(&st, 0u, now));
    CHECK(breath_owner_drying_start(&st, 12u, now));
    CHECK(st.policy.dry_end_us == 43201000000ull);
    breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, 11000000u);
    CHECK(breath_owner_drying_start(&st, 12u, 11000000u));
    CHECK(st.policy.dry_start_us == 1000000u);
    CHECK(st.policy.dry_end_us == 43201000000ull);
}

/** Leaving Dry cancels its deadline for the next mode and for a later return to Dry. */
static void test_leave_dry(void)
{
    const breath_mode_t modes[] = {BREATH_MODE_ON, BREATH_MODE_AUTO};
    const uint64_t end = 3601000000ull;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_owner_state_t st;
    breath_state_record_t record;
    breath_effects_t fx;

    add_abs_print(&in);
    for (unsigned i = 0; i < 2; ++i) {
        breath_owner_init(&st, 1000000u);
        breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, 1000000u);
        CHECK(breath_owner_drying_start(&st, 1u, 1000000u));
        breath_owner_step(&st, &in, end - 5600000u, &fx);
        breath_owner_step(&st, &in, end - 600000u, &fx);
        breath_owner_step(&st, &in, end - 50000u, &fx);
        CHECK(fx.heater_on && fx.heater_deadline_us == end);

        breath_owner_set_mode(&st, modes[i], true, false, end - 25000u);
        breath_owner_step(&st, &in, end - 25000u, &fx);
        CHECK(fx.heater_on && fx.heater_deadline_us == end + 75000u);
        breath_owner_step(&st, &in, end + 25000u, &fx);
        CHECK(fx.heater_on && fx.heater_deadline_us == end + 125000u);
        CHECK(!st.safety.latched);

        /* Re-enter before another cycle would end. Neither RAM nor the restart record may resume it. */
        breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, end + 30000u);
        CHECK(breath_owner_drying_start(&st, 1u, end + 30000u));
        breath_owner_set_mode(&st, modes[i], true, false, end + 35000u);
        breath_owner_state_record(&st, end + 35000u, &record);
        CHECK(record.selected == modes[i] && record.enabled && !record.dry_running);
        breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, end + 40000u);
        breath_owner_state_record(&st, end + 40000u, &record);
        CHECK(!record.dry_running && record.dry_left_s == 0 && record.dry_total_s == 0);
        breath_owner_step(&st, &in, end + 40000u, &fx);
        CHECK(!fx.heater_on && fx.cooling && st.policy_out.reason == BREATH_REASON_DRY_READY);
    }
}

/** Finding F14: disabling keeps the selected mode; the next enable starts that mode again. */
static void test_enable_keeps_mode(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_set_enabled(&st, false, false, now);
    CHECK(!st.enabled);
    CHECK(st.selected == BREATH_MODE_ON);
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);

    breath_owner_set_enabled(&st, true, false, now);
    CHECK(st.enabled && st.selected == BREATH_MODE_ON);
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater); /* Off is a heater-off transition: the thermostat still waits 2 s. */
    now += 1500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater); /* The dwell elapsed, but the blower starts its 500 ms pre-run now. */
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);
}

/** Auto starts enabled at boot but heats only after a live ABS print is healthy for five seconds. */
static void test_boot_auto_enabled_waits_for_print(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u;
    uint64_t live_us;
    unsigned i;

    breath_owner_init(&st, now);
    CHECK(st.selected == BREATH_MODE_AUTO && st.enabled);
    for (i = 0; i < 300u; i++) {
        breath_owner_step(&st, &in, now, &fx);
        apply(&fx, &heater, &blower);
        CHECK(!heater);
        now += 20000u;
    }
    CHECK(st.selected == BREATH_MODE_AUTO && st.enabled);
    CHECK(st.policy_out.reason == BREATH_REASON_NO_PRINTER);

    add_abs_print(&in);
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    live_us = now;
    now = live_us + 4999999u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    now = live_us + 5000000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    CHECK(blower); /* The blower pre-run starts when heat becomes wanted. */
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);
    CHECK(st.policy_out.target_c == 45);
}

/*
 * Contract: a restart keeps the last operating state. breath_owner_state_record of the old owner, applied with
 * breath_owner_restore to a freshly initialized owner, gives the same mode, the same on or off state, and the same
 * drying time left and duration. A restored Off stays off through a live ABS print. Defect: a boot that always starts
 * in Auto and on (an Off unit heats during the next print), a restore that loses the drying time or the duration, or a
 * record that reports a timer with less than one second left. Why no stronger test: the persist suite checks only the
 * bytes; this is the only test of the owner side of the restart.
 */
static void test_restart_keeps_state(void)
{
    breath_owner_state_t st;
    breath_owner_state_t boot;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_state_record_t rec;
    breath_effects_t fx;
    breath_project_extra_t extra;
    breath_snapshot_t snap;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u;
    unsigned i;

    /* Off with On selected survives the restart and stays off through a live ABS print. */
    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_set_enabled(&st, false, false, now);
    breath_owner_state_record(&st, now, &rec);
    CHECK(rec.selected == BREATH_MODE_ON && !rec.enabled && !rec.dry_running);
    breath_owner_init(&boot, 300000u);
    breath_owner_restore(&boot, &rec, 300000u);
    add_abs_print(&in);
    now = 300000u;
    for (i = 0; i < 600u; i++) {
        breath_owner_step(&boot, &in, now, &fx);
        apply(&fx, &heater, &blower);
        CHECK(!heater && !blower);
        now += 20000u;
    }
    CHECK(boot.selected == BREATH_MODE_ON && !boot.enabled);

    /* A 12 h drying run, one hour in, resumes with 11 h left of 12 h. */
    now = 1000000u;
    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, now);
    CHECK(breath_owner_drying_start(&st, 12u, now));
    breath_owner_state_record(&st, now + 3600000000ull, &rec);
    CHECK(rec.selected == BREATH_MODE_DRY && rec.enabled && rec.dry_running);
    CHECK(rec.dry_left_s == 39600u && rec.dry_total_s == 43200u);
    breath_owner_init(&boot, 300000u);
    breath_owner_restore(&boot, &rec, 300000u);
    memset(&extra, 0, sizeof(extra));
    breath_owner_project(&boot, &extra, 300000u, &snap);
    CHECK(snap.mode == BREATH_MODE_DRY && snap.dry.running);
    CHECK(snap.dry.have_left && snap.dry.left_s == 39600u);
    CHECK(snap.dry.have_total && snap.dry.total_s == 43200u);

    /* Less than one second left is not a running timer; exactly one second is. */
    breath_owner_state_record(&st, st.policy.dry_end_us - 999999u, &rec);
    CHECK(!rec.dry_running && rec.dry_left_s == 0u && rec.dry_total_s == 0u);
    breath_owner_state_record(&st, st.policy.dry_end_us - 1000000u, &rec);
    CHECK(rec.dry_running && rec.dry_left_s == 1u);
}

/** The heater off at 2 s anchors a fixed 60 s postrun; temperatures never shorten it. */
static void test_postrun_fixed_60s(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_owner_inputs_t cool = inputs(20.0, 20.0);
    breath_owner_inputs_t hot = inputs(90.0, 90.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u;
    uint64_t t;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    now = 1500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);

    /* Take the unit off at the actual heater-off time 2000000 us. */
    now = 2000000u;
    breath_owner_set_enabled(&st, false, false, now);
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    CHECK(blower);
    CHECK(st.postrun_active && st.postrun_start_us == 2000000u);

    /* Cool and hot temperatures do not change the deadline. */
    for (t = 3000000u; t < 61999999u; t += 1000000u) {
        const breath_owner_inputs_t *step_in = (t == 30000000u) ? &cool : (t == 40000000u) ? &hot : &in;

        breath_owner_step(&st, step_in, t, &fx);
        apply(&fx, &heater, &blower);
        CHECK(!heater);
        CHECK(blower);
        CHECK(st.postrun_start_us == 2000000u); /* No temperature moves the anchor. */
        CHECK(st.policy_out.demand == BREATH_DEMAND_NONE); /* No filter demand. */
    }
    breath_owner_step(&st, &in, 61999999u, &fx);
    apply(&fx, &heater, &blower);
    CHECK(blower);
    CHECK(st.postrun_active);
    breath_owner_step(&st, &in, 62000000u, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!blower);
    CHECK(!st.postrun_active);
}

/** Off clears the RAM fault, keeps the selected mode, and an unrepaired sensor still blocks enable. */
static void test_off_clears_ram_fault(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    now = 1500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater && st.lease.valid);

    /* An open chamber trips the first fault: heater off, lease cancelled, fixed postrun. */
    in.chamber = sensor_fault(BREATH_NTC_FAULT_OPEN);
    now = 1550000u; /* Inside the lease: the sensor fault is the first cause, not a lease expiry. */
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    CHECK(st.safety.latched && st.safety.fault == BREATH_FAULT_SENSOR_OPEN);
    CHECK(!st.lease.valid);
    CHECK(st.postrun_active && st.postrun_start_us == now);
    CHECK(st.op == BREATH_OP_FAULT);

    /* Off: heater low, lease cancelled, fault cleared, selected kept. */
    breath_owner_set_enabled(&st, false, false, now);
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    CHECK(!st.safety.latched && st.safety.fault == BREATH_FAULT_CODE_NONE);
    CHECK(!st.enabled);
    CHECK(st.selected == BREATH_MODE_ON);
    CHECK(!st.heater_cmd && !st.lease.valid);
    CHECK(st.postrun_start_us == 1550000u); /* The running postrun keeps its deadline. */

    /* An unrepaired sensor still blocks the next enable through admission. */
    breath_owner_set_enabled(&st, true, false, now);
    now += 100000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    CHECK(st.safety.latched && st.safety.fault == BREATH_FAULT_SENSOR_OPEN);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
}

/*
 * Contract: a new enable is a new operation: the heater waits for the thermostat 2 s off dwell measured from the
 * actual heater-off time and for a fresh 500 ms blower pre-run. Defect: a re-enable that reheats from the previous
 * operation's dwell or from the previous blower start instead of restarting both. Why no stronger test: this drives
 * the owner Off path, the thermostat, and the pre-run together; the real timer cannot run on the host.
 */
static void test_new_enable_requires_new_prerun(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t off_us = 1600000u; /* Actual heater-off time of the first operation. */
    uint64_t enable_us;         /* Re-enable time after the blower stopped. */
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    now = 1500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);

    /* A re-enable keeps the 2 s dwell that runs from the actual heater-off time. */
    breath_owner_set_mode(&st, BREATH_MODE_OFF, false, false, off_us);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, off_us);
    CHECK(st.enabled && st.selected == BREATH_MODE_ON);
    breath_owner_step(&st, &in, off_us, &fx);
    apply(&fx, &heater, &blower);
    CHECK(blower && !heater);
    breath_owner_step(&st, &in, off_us + 499999u, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater); /* The pre-run is not complete yet. */
    breath_owner_step(&st, &in, off_us + 500000u, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater); /* The pre-run is done, but the thermostat still needs 2 s off. */
    breath_owner_step(&st, &in, off_us + 1999999u, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    breath_owner_step(&st, &in, off_us + 2000000u, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);

    /* Off at 3.7 s: the blower runs the fixed 60 s postrun from the heater-off time and then stops. */
    breath_owner_set_mode(&st, BREATH_MODE_OFF, false, false, 3700000u);
    breath_owner_step(&st, &in, 3700000u + 60000000u, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater && !blower);

    /* With the dwell long past and the blower stopped, only a fresh pre-run can hold the heater off. */
    enable_us = 70000000u;
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, enable_us);
    breath_owner_step(&st, &in, enable_us, &fx);
    apply(&fx, &heater, &blower);
    CHECK(blower && !heater);
    breath_owner_step(&st, &in, enable_us + 499999u, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater);
    breath_owner_step(&st, &in, enable_us + 500000u, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);
}

/** A mode request with enable false selects the mode and leaves every output off. */
static void test_mode_request_honors_enable_false(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = true;
    bool blower = true;
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, false, false, now);
    CHECK(st.selected == BREATH_MODE_ON);
    CHECK(!st.enabled);
    CHECK(!st.heater_cmd && !st.lease.valid);
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(!heater && !blower);
    CHECK(st.op == BREATH_OP_OFF);
}

/** Pause, offline, warning, and Failed each hold heat off for ten 20 ms passes. */
static void hold_case(bool paused, bool live, bool error)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    bool heater = false;
    bool blower = false;
    uint64_t now = 1000000u;
    unsigned i;

    add_abs_print(&in);
    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx); /* The healthy period starts with the live print. */
    now += 5000000u;
    breath_owner_step(&st, &in, now, &fx); /* Heat is wanted; the blower pre-run starts. */
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    apply(&fx, &heater, &blower);
    CHECK(heater);

    /* The adapter folds a warning or a Failed phase into printer.error before this pass (F7). */
    in.printer.paused = paused;
    in.printer.live = live;
    in.printer.error = error;
    for (i = 0; i < 10u; i++) {
        now += 20000u;
        breath_owner_step(&st, &in, now, &fx);
        apply(&fx, &heater, &blower);
        CHECK(!heater);
        CHECK(fx.heater_set && !fx.heater_on);
        CHECK(st.policy_out.demand != BREATH_DEMAND_HEAT);
        CHECK(st.policy_out.has_inhibit); /* The policy owns the printer hold. */
        CHECK(!st.safety.latched);        /* A hold is an inhibit, never a fault. */
    }
}

/** Covers the four printer holds through the real owner pass. */
static void test_printer_hold_ten_passes(void)
{
    hold_case(true, true, false);   /* Pause. */
    hold_case(false, false, false); /* Offline link. */
    hold_case(false, true, true);   /* Warning or Failed, folded into error. */
}

/* Contract: a native mode Off takes the Off path and keeps the selected operating mode. Defect: mode Off assigned
 * selected=OFF, so a later enable stayed off. Why no stronger test: the owner set_mode path is the only place that
 * distinguishes a native Off from a disable. */
static void test_mode_off_keeps_selected(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;

    breath_owner_init(&st, 1000000u);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, 1000000u);
    breath_owner_set_mode(&st, BREATH_MODE_OFF, true, false, 1000000u);
    CHECK(st.selected == BREATH_MODE_ON);
    CHECK(!st.enabled);
    CHECK(st.op == BREATH_OP_OFF);
    breath_owner_step(&st, &in, 1000000u, &fx);
    CHECK(fx.heater_set && !fx.heater_on);
}

/* Contract: the Dry deadline is a normal completion. Defect: the capped lease or its ISR-off record latched stale
 * or lease at the end of a normal drying run, also when the ISR time is later than the pass time. Why no stronger test: this drives the owner reconciliation and the
 * policy pass together; the real timer cannot run on the host. */
static void test_dry_deadline_is_normal_stop(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, now);
    CHECK(breath_owner_drying_start(&st, 1u, now));
    st.policy.dry_end_us = now + 1000000u; /* A short deadline for the unit check. */
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.heater_cmd);
    CHECK(breath_lease_renew(&st.lease, st.policy.dry_end_us - 50000u, st.policy.dry_end_us));
    in.sample_valid_until_us = st.policy.dry_end_us + 1u;
    in.isr_off_seq = 1u;
    in.isr_off_us = st.policy.dry_end_us;
    breath_owner_step(&st, &in, st.policy.dry_end_us, &fx);
    CHECK(!st.safety.latched);
    CHECK(!st.heater_cmd);
    CHECK(st.postrun_active);
    CHECK(st.postrun_start_us == 2000000u);
    CHECK(!st.policy.dry_running);

    /* The ISR fires at the deadline during the sampling of a pass that started 3 ms earlier: still a normal stop. */
    now = 1000000u;
    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, now);
    CHECK(breath_owner_drying_start(&st, 1u, now));
    st.policy.dry_end_us = now + 1000000u;
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    in.isr_off_seq = 0u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.heater_cmd);
    CHECK(breath_lease_renew(&st.lease, st.policy.dry_end_us - 50000u, st.policy.dry_end_us));
    in.sample_valid_until_us = st.policy.dry_end_us + 1u;
    in.isr_off_seq = 1u;
    in.isr_off_us = 2000000u;
    breath_owner_step(&st, &in, 1997000u, &fx);
    CHECK(!st.safety.latched);
    CHECK(!st.heater_cmd);
    CHECK(st.postrun_active);
    CHECK(st.postrun_start_us == 1997000u);
}

/* A mode command between timer expiry and reconciliation cannot turn the armed Dry stop into a fault.
 * Only this test drives both timer paths after the command has cancelled future drying. */
static void test_dry_expiry_before_mode_change(void)
{
    for (unsigned isr = 0; isr < 2; isr++) {
        breath_owner_state_t st;
        breath_owner_inputs_t in = inputs(25.0, 30.0);
        breath_effects_t fx;
        const uint64_t end = 1550000u;

        breath_owner_init(&st, 1000000u);
        breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, 1000000u);
        CHECK(breath_owner_drying_start(&st, 1u, 1000000u));
        st.policy.dry_end_us = end;
        breath_owner_step(&st, &in, 1000000u, &fx);
        breath_owner_step(&st, &in, 1500000u, &fx);
        CHECK(fx.heater_on && fx.heater_deadline_us == end);
        in.isr_off_seq = isr;
        in.isr_off_us = end;
        in.sample_valid_until_us = end + 1000u;
        breath_owner_set_mode(&st, BREATH_MODE_AUTO, true, false, end + 1u);
        breath_owner_step(&st, &in, end + 2u, &fx);
        CHECK(!st.safety.latched && !fx.heater_on);
        CHECK(!st.policy.dry_running && st.lease.expires_us == end + 2u + 100000u);
    }
}

/* Contract: an ISR stop at the Dry time is normal only when the lease was capped at that deadline and the sample
 * stayed valid past it. Defect: an ordinary lease or a stale sample serviced at the Dry time was suppressed as
 * completion, hiding a loss of control. Why no stronger test: this drives the reconciliation with an explicit
 * lease and sample record; the real 1 ms ISR cannot run on the host. */
static void test_dry_deadline_rejects_unexpected_stop(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, now);
    CHECK(breath_owner_drying_start(&st, 1u, now));
    st.policy.dry_end_us = now + 1000000u;
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.heater_cmd);
    st.lease.valid = true;
    st.lease.expires_us = 1900000u; /* An ordinary lease, not the Dry cap. */
    in.sample_valid_until_us = 2000001u;
    in.isr_off_seq = 1u;
    in.isr_off_us = 2000000u;
    breath_owner_step(&st, &in, 2000000u, &fx);
    CHECK(st.safety.latched);
    CHECK(st.safety.fault == BREATH_FAULT_STALE);

    /* A lease capped at the Dry deadline is still unexpected when the sample expired at that time. */
    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, now);
    CHECK(breath_owner_drying_start(&st, 1u, now));
    st.policy.dry_end_us = now + 1000000u;
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.heater_cmd);
    CHECK(breath_lease_renew(&st.lease, st.policy.dry_end_us - 50000u, st.policy.dry_end_us));
    in.sample_valid_until_us = st.policy.dry_end_us; /* Not past the deadline. */
    in.isr_off_seq = 1u; /* The driver resets its count per consume, so a later record is 1 again. */
    in.isr_off_us = st.policy.dry_end_us;
    breath_owner_step(&st, &in, st.policy.dry_end_us, &fx);
    CHECK(st.safety.latched);
    CHECK(st.safety.fault == BREATH_FAULT_STALE);
}

/* Contract: a repeated report of an already latched fault does not restart a finished postrun. Defect: every
 * failed GPIO apply restarted the 60 s postrun forever without a heater-on transition. Why no stronger test: the
 * repeated call is the production driver-failure path; only the timer cannot run on the host. */
static void test_repeated_failure_keeps_postrun_finished(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.heater_cmd);
    breath_owner_driver_failed(&st, now + 1000u);
    CHECK(st.postrun_active);
    now += 1000u + 60000000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(!st.postrun_active);
    breath_owner_driver_failed(&st, now + 1000u);
    CHECK(!st.postrun_active); /* The heater was off and the fault was already latched. */
}

/* Contract: a debounced panel Power short press reaches the owner and takes the Off path. Defect: the panel state
 * machine was compiled but never called, so the physical Power button did nothing. Why no stronger test: the GPIO
 * sampling cannot run on the host; this drives the production debounce and the owner command. */
static void test_panel_power_off(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;

    breath_owner_init(&st, 900000u);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, 900000u);
    breath_owner_step(&st, &in, 900000u, &fx); /* Release at boot: a held key is ignored. */
    in.panel_pressed_mask = (uint8_t)(1u << BREATH_KEY_POWER);
    breath_owner_step(&st, &in, 1000000u, &fx);
    breath_owner_step(&st, &in, 1040000u, &fx);
    in.panel_pressed_mask = 0u;
    breath_owner_step(&st, &in, 1080000u, &fx);
    breath_owner_step(&st, &in, 1120000u, &fx);
    CHECK(!st.enabled);
    CHECK(st.selected == BREATH_MODE_ON);
    CHECK(!st.heater_cmd);
    CHECK(st.op == BREATH_OP_OFF);
}

/* Contract: a refused member of a combined change leaves the owner state byte-identical, so a target or mode that
 * precedes the refusal is not applied. Defect: each request of a frame applied on its own, so a Dry mode committed
 * before the zero-hour drying start was refused. Why no stronger test: the owner task and the settings record cannot
 * run on the host; this drives the pure check that the owner executes. */
/*
 * Contract: the 5 s Power hold asks for the hotspot once and changes neither the mode nor the enable state, and the
 * LED states follow the panel rule: the hotspot blinks the Dry LED in every mode, and a bound printer that is not
 * live blinks the Auto LED and clears the other mode LEDs. Defect: a hotspot request that repeats on every pass or
 * falls through to the short Power action, a hotspot blink lost in Auto or On, or a printer problem that leaves the
 * selected mode LED solid. Why no stronger test: the panel suite covers the pure rule and the hold, and this suite is
 * the only one that drives them through the owner state.
 */
static void test_panel_hotspot_and_leds(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    uint64_t now = 900000u; /* Before the first pass, so the boot release is not a hold. */
    unsigned i;
    unsigned requests = 0u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);

    in.panel_pressed_mask = (uint8_t)(1u << BREATH_KEY_POWER);
    breath_owner_step(&st, &in, now + 100000u, &fx);
    breath_owner_step(&st, &in, now + 140000u, &fx);
    CHECK(!fx.hotspot_request);
    for (i = 0; i < 60u; i++) {
        now += 100000u;
        breath_owner_step(&st, &in, now, &fx);
        if (fx.hotspot_request) {
            requests++;
        }
    }
    CHECK(requests == 1u); /* Exactly one pass asks, once per press. */
    CHECK(st.enabled && st.selected == BREATH_MODE_ON);
    CHECK(st.heater_cmd == false || fx.heater_set);

    /* The hotspot blinks Dry in Auto. */
    in.panel_pressed_mask = 0u;
    breath_owner_step(&st, &in, now + 100000u, &fx);
    breath_owner_step(&st, &in, now + 200000u, &fx);
    CHECK(fx.leds_set);
    breath_owner_set_mode(&st, BREATH_MODE_AUTO, true, false, now + 300000u);
    in.ap_blink = true;
    breath_owner_step(&st, &in, now + 300000u, &fx);
    CHECK(fx.leds[BREATH_KEY_DRY] == BREATH_LED_BLINK1);
    in.ap_blink = false;

    /* On mode with a bound printer that is not live: Auto blinks and On is off. */
    in.printer.bound = true;
    in.printer.live = false;
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now + 400000u);
    breath_owner_step(&st, &in, now + 400000u, &fx);
    CHECK(fx.leds[BREATH_KEY_AUTO] == BREATH_LED_BLINK1);
    CHECK(fx.leds[BREATH_KEY_ON] == BREATH_LED_OFF);
}

/*
 * Contract: the pure projection is the only native snapshot. It prefers the safety inhibit over the policy inhibit,
 * derives the drying total and the remaining minutes from the policy deadlines, counts the purge and cooldown
 * seconds from now_us, and reports the preset target in every mode. Defect: a projector that reports the policy code
 * while safety refuses heat, one that keeps the last drying target of another mode, or one that leaves the timer and
 * cooldown fields unset. Why no stronger test: the native JSON suite covers the serializer, and only this test drives
 * the projection inputs directly.
 */
static void test_owner_project(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    breath_project_extra_t extra;
    breath_snapshot_t snap;
    uint64_t now = 1000000u;

    memset(&extra, 0, sizeof(extra));
    extra.filter_used_valid = true;
    extra.filter_used_s = 7200u;
    extra.filter_persist_ok = true;
    extra.boot_id = 0x1234u;
    extra.seq = 42u;

    /* Auto with no printer bound: the policy inhibit reaches the snapshot. */
    breath_owner_init(&st, now);
    breath_owner_step(&st, &in, now, &fx);
    breath_owner_project(&st, &extra, now, &snap);
    CHECK(snap.have_inhibit);
    CHECK(snap.inhibit == BREATH_INHIBIT_CODE_NO_PRINTER);
    CHECK(snap.filter.used_valid && snap.filter.used_h == 2.0f);
    CHECK(snap.filter.persist_ok);
    CHECK(snap.boot_id == 0x1234u && snap.seq == 42u);
    CHECK(snap.chamber.valid && snap.element.valid);

    /* The safety code wins over the policy code. */
    in.strap_ok = false;
    breath_owner_step(&st, &in, now, &fx);
    breath_owner_project(&st, &extra, now, &snap);
    CHECK(snap.have_inhibit && snap.inhibit == BREATH_INHIBIT_CODE_STRAP);
    in.strap_ok = true;

    /* Dry with the PETG preset: a 12 h timer projects the total and the remaining seconds. */
    in.settings.dry.preset = BREATH_DRY_PETG;
    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_DRY, true, false, now);
    breath_owner_step(&st, &in, now, &fx); /* Copies the candidate settings into the owner inputs. */
    CHECK(breath_owner_drying_start(&st, breath_dry_hours(&in.settings.dry), now));
    breath_owner_project(&st, &extra, now + 60000000u, &snap);
    CHECK(snap.dry.running);
    CHECK(snap.dry.target_c == 60);
    CHECK(snap.dry.have_total && snap.dry.total_s == 43200u);
    CHECK(snap.dry.have_left && snap.dry.left_s == 43140u);

    /* A purge in progress reports its remaining seconds. */
    memset(&extra, 0, sizeof(extra));
    st.policy.purge_running = true;
    st.policy.purge_end_us = now + 214000000u;
    breath_owner_project(&st, &extra, now, &snap);
    CHECK(snap.have_purge_left && snap.purge_left_s == 214u);

    /* An active postrun reports the whole seconds left of the fixed 60 s fan run, rounded up: 17.5 s left is 18. */
    st.postrun_active = true;
    st.postrun_start_us = now - 42500000u;
    breath_owner_project(&st, &extra, now, &snap);
    CHECK(snap.have_cool && snap.cool_left_s == 18u);
}

/*
 * Contract: a publish happens only when a client must see a change. Temperature digits, sample age, and the timer
 * seconds ride the 1 Hz sequence change, so they never trigger a touch on their own. Defect: a comparison that
 * touches the state on every pass, or one that misses a mode, inhibit, LED, or sequence change. Why no stronger test:
 * the projection test covers the values, and this test isolates the comparison.
 */
static void test_snapshot_changed(void)
{
    breath_snapshot_t a;
    breath_snapshot_t b;

    memset(&a, 0, sizeof(a));
    a.chamber.valid = true;
    a.chamber.c = 30.0;
    a.chamber.age_ms = 20u;
    a.seq = 7u;
    b = a;
    CHECK(!breath_snapshot_changed(&a, &b));

    b.chamber.c = 31.5;
    b.chamber.age_ms = 40u;
    CHECK(!breath_snapshot_changed(&a, &b));

    b = a;
    b.element_gpio = 1;
    CHECK(breath_snapshot_changed(&a, &b));

    b = a;
    b.op = BREATH_OP_HEATING;
    CHECK(breath_snapshot_changed(&a, &b));

    b = a;
    b.leds[3] = BREATH_LED_BLINK2;
    CHECK(breath_snapshot_changed(&a, &b));

    b = a;
    b.seq = 8u;
    CHECK(breath_snapshot_changed(&a, &b));
}

static void test_batch_check_refuses_without_commit(void)
{
    breath_owner_state_t st;              /* Owner state under test. */
    breath_owner_state_t scratch;         /* Candidate state. */
    breath_owner_state_t before;          /* Saved copy. */
    breath_owner_inputs_t in = inputs(25.0, 30.0); /* Copied inputs. */
    breath_settings_t settings = in.settings;      /* Candidate settings. */
    breath_request_t requests[2];         /* Dry mode plus a drying start. */
    breath_result_t result;               /* Check result. */
    uint64_t now = 1000000u;              /* Fixed time. */

    settings.dry.preset = BREATH_DRY_CUSTOM;
    settings.dry.custom_h = 0u;
    memset(requests, 0, sizeof(requests));
    requests[0].cmd = BREATH_CMD_MODE;
    requests[0].mode = BREATH_MODE_DRY;
    requests[0].enable = true;
    requests[1].cmd = BREATH_CMD_DRYING_START;
    breath_owner_init(&st, now);
    before = st;

    result = breath_owner_batch_check(&st, &scratch, requests, 2u, &settings, now);
    CHECK(result.status == BREATH_STATUS_BAD_REQUEST);
    CHECK(result.reason == BREATH_REASON_BAD_ARGUMENT);
    CHECK(memcmp(&st, &before, sizeof(st)) == 0);
    CHECK(st.selected == BREATH_MODE_AUTO);
    CHECK(st.enabled);
    CHECK(!st.policy.dry_running);
}

/* Contract: the same combined change succeeds when the custom time is nonzero, and only the caller's commit copies
 * the checked state. Defect: a batch that applies to the live state on success would run the state machine before
 * the settings commit, and a batch that checks only the last request would accept the pair. Why no stronger test:
 * the flash record and the owner task cannot run on the host. */
static void test_batch_check_accepts_dry_start(void)
{
    breath_owner_state_t st;              /* Owner state under test. */
    breath_owner_state_t scratch;         /* Candidate state. */
    breath_owner_state_t before;          /* Saved copy. */
    breath_owner_inputs_t in = inputs(25.0, 30.0); /* Copied inputs. */
    breath_settings_t settings = in.settings;      /* Candidate settings. */
    breath_request_t requests[2];         /* Dry mode plus a drying start. */
    breath_result_t result;               /* Check result. */
    uint64_t now = 1000000u;              /* Fixed time. */

    settings.dry.preset = BREATH_DRY_CUSTOM;
    settings.dry.custom_h = 8u;
    memset(requests, 0, sizeof(requests));
    requests[0].cmd = BREATH_CMD_MODE;
    requests[0].mode = BREATH_MODE_DRY;
    requests[0].enable = true;
    requests[1].cmd = BREATH_CMD_DRYING_START;
    breath_owner_init(&st, now);
    before = st;

    result = breath_owner_batch_check(&st, &scratch, requests, 2u, &settings, now);
    CHECK(result.status == BREATH_STATUS_OK);
    CHECK(result.reason == BREATH_REASON_COMPLETED);
    CHECK(memcmp(&st, &before, sizeof(st)) == 0); /* Nothing is live until the caller commits. */
    CHECK(scratch.selected == BREATH_MODE_DRY);
    CHECK(scratch.enabled);
    CHECK(scratch.policy.dry_running);
    CHECK(scratch.policy.dry_end_us == now + 28800000000ull);
    CHECK(scratch.inputs.settings.dry.custom_h == 8u);

    st = scratch;
    CHECK(st.selected == BREATH_MODE_DRY);
    CHECK(st.policy.dry_running);
}

/*
 * Contract: a drying start outside Dry mode is a conflict that changes neither the live state nor the scratch copy.
 * Defect: a start accepted in Auto or On that runs a drying timer the operator never selected, or a refusal that
 * leaves part of the requested change applied. Why no stronger test: the accepted-start test begins in Dry mode, so
 * only this test pins the mode gate and the refusal status.
 */
static void test_batch_check_refuses_dry_start_outside_dry(void)
{
    breath_owner_state_t st;              /* Owner state under test. */
    breath_owner_state_t scratch;         /* Candidate state. */
    breath_owner_state_t before;          /* Saved copy. */
    breath_owner_inputs_t in = inputs(25.0, 30.0); /* Copied inputs. */
    breath_settings_t settings = in.settings;      /* Candidate settings. */
    breath_request_t requests[1];         /* One drying start. */
    breath_result_t result;               /* Check result. */
    uint64_t now = 1000000u;              /* Fixed time. */

    settings.dry.preset = BREATH_DRY_CUSTOM;
    settings.dry.custom_h = 8u;
    memset(requests, 0, sizeof(requests));
    requests[0].cmd = BREATH_CMD_DRYING_START;
    breath_owner_init(&st, now);
    CHECK(st.selected == BREATH_MODE_AUTO);
    before = st;
    memset(&scratch, 0xA5, sizeof(scratch));

    result = breath_owner_batch_check(&st, &scratch, requests, 1u, &settings, now);
    CHECK(result.status == BREATH_STATUS_CONFLICT);
    CHECK(result.reason == BREATH_REASON_NOT_DRY);
    CHECK(memcmp(&st, &before, sizeof(st)) == 0);
    CHECK(!st.policy.dry_running);

    /* On mode is refused the same way. */
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    before = st;
    result = breath_owner_batch_check(&st, &scratch, requests, 1u, &settings, now);
    CHECK(result.status == BREATH_STATUS_CONFLICT && result.reason == BREATH_REASON_NOT_DRY);
    CHECK(memcmp(&st, &before, sizeof(st)) == 0);
}

/*
 * Contract: the first refused request stops the batch, so the requests after it never reach the candidate state and
 * the live state stays unchanged. Defect: a refusal that lets the remaining requests run on the candidate, so the
 * caller commits a partially applied change. Why no stronger test: the drying refusal itself is covered by the
 * outside-Dry test; this covers its position in a batch, and only the candidate can show a request after the
 * refusal.
 */
static void test_batch_check_stops_at_first_refusal(void)
{
    breath_owner_state_t st;              /* Owner state under test. */
    breath_owner_state_t scratch;         /* Candidate state. */
    breath_owner_state_t before;          /* Saved copy. */
    breath_owner_inputs_t in = inputs(25.0, 30.0); /* Copied inputs. */
    breath_settings_t settings = in.settings;      /* Candidate settings. */
    breath_request_t requests[3];         /* Enable, a refused drying start, and a drying stop. */
    breath_result_t result;               /* Check result. */
    uint64_t dry_end = 4600000000ull;     /* Candidate drying deadline that the stop would clear. */
    uint64_t now = 1000000u;              /* Fixed time. */

    memset(requests, 0, sizeof(requests));
    requests[0].cmd = BREATH_CMD_ENABLE;
    requests[0].enable = true;
    requests[1].cmd = BREATH_CMD_DRYING_START; /* Refused: Auto is selected. */
    requests[2].cmd = BREATH_CMD_DRYING_STOP;
    breath_owner_init(&st, now);
    st.enabled = false;
    st.policy.dry_running = true;
    st.policy.dry_end_us = dry_end;
    before = st;

    result = breath_owner_batch_check(&st, &scratch, requests, 3u, &settings, now);
    CHECK(result.status == BREATH_STATUS_CONFLICT);
    CHECK(result.reason == BREATH_REASON_NOT_DRY);
    CHECK(memcmp(&st, &before, sizeof(st)) == 0);
    CHECK(!st.enabled);           /* The enable before the refusal did not reach the live state. */
    CHECK(st.policy.dry_running); /* The drying stop after the refusal did not run. */
    /* The candidate holds the enable that ran before the refusal, and it still holds the drying deadline, so the
     * stop after the refusal did not run on it. */
    CHECK(scratch.enabled);
    CHECK(scratch.policy.dry_running);
    CHECK(scratch.policy.dry_end_us == dry_end);
}

/*
 * Contract: a drying start requires Dry selected and switched on, and a change that enables first and then starts
 * drying succeeds. Defect: a drying timer that runs while the unit is off, so the panel shows Off with a countdown.
 * Why no stronger test: the outside-Dry test only covers a different mode, not the enabled state.
 */
static void test_dry_start_requires_enabled(void)
{
    breath_owner_state_t st;              /* Owner state under test. */
    breath_owner_state_t scratch;         /* Candidate state. */
    breath_owner_state_t before;          /* Saved copy. */
    breath_owner_inputs_t in = inputs(25.0, 30.0); /* Copied inputs. */
    breath_settings_t settings = in.settings;      /* Candidate settings. */
    breath_request_t requests[2];         /* Enable and a drying start. */
    breath_result_t result;               /* Check result. */
    uint64_t now = 1000000u;              /* Fixed time. */

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_DRY, false, false, now);
    CHECK(st.selected == BREATH_MODE_DRY && !st.enabled);
    CHECK(!breath_owner_drying_start(&st, 6u, now));
    CHECK(!st.policy.dry_running);

    memset(requests, 0, sizeof(requests));
    requests[0].cmd = BREATH_CMD_DRYING_START;
    before = st;
    result = breath_owner_batch_check(&st, &scratch, requests, 1u, &settings, now);
    CHECK(result.status == BREATH_STATUS_CONFLICT && result.reason == BREATH_REASON_NOT_DRY);
    CHECK(memcmp(&st, &before, sizeof(st)) == 0);

    requests[0].cmd = BREATH_CMD_ENABLE;
    requests[0].enable = true;
    requests[1].cmd = BREATH_CMD_DRYING_START;
    result = breath_owner_batch_check(&st, &scratch, requests, 2u, &settings, now);
    CHECK(result.status == BREATH_STATUS_OK);
    CHECK(scratch.enabled && scratch.selected == BREATH_MODE_DRY && scratch.policy.dry_running);
}

/*
 * Contract: every nonzero ISR-off count is a new record, because the driver resets the count when the owner consumes
 * it; an ISR time later than the pass time is clamped to the pass time. Defect: the second ISR kill of a boot arrives
 * with count 1 again and is ignored, so the owner keeps a heater command the ISR already dropped; or a future ISR
 * time underflows the postrun interval and ends the postrun in the same pass. Why no stronger test: test_isr_record
 * covers only the first record with an ISR time equal to the pass time.
 */
static void test_isr_second_record_and_future_time(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.heater_cmd);
    in.isr_off_seq = 1u;
    in.isr_off_us = now + 10000u;
    now += 10000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.safety.latched && st.safety.fault == BREATH_FAULT_STALE);
    CHECK(st.fault_seq == 1u);
    in.isr_off_seq = 0u;
    in.isr_off_us = 0u;

    /* The operator clears the fault and heats again: the 2 s thermostat dwell, then a new 500 ms blower pre-run. */
    breath_owner_set_enabled(&st, false, false, now);
    breath_owner_set_enabled(&st, true, false, now);
    now += 2000000u;
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.heater_cmd && !st.safety.latched);

    /* The second ISR kill of this boot has count 1 again and must latch a new fault. */
    in.isr_off_seq = 1u;
    in.isr_off_us = now + 10000u;
    now += 10000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(!st.heater_cmd && fx.heater_set && !fx.heater_on);
    CHECK(st.safety.latched && st.safety.fault == BREATH_FAULT_STALE);
    CHECK(st.fault_seq == 2u);

    /* An ISR time later than the pass time anchors the postrun at the pass time, so the postrun keeps running. */
    breath_owner_init(&st, 1000000u);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, 1000000u);
    in.isr_off_seq = 0u;
    in.isr_off_us = 0u;
    now = 1000000u;
    breath_owner_step(&st, &in, now, &fx);
    now += 500000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.heater_cmd);
    now += 10000u;
    in.isr_off_seq = 1u;
    in.isr_off_us = now + 5000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.postrun_active && st.postrun_start_us == now);
    in.isr_off_seq = 0u;
    in.isr_off_us = 0u;
    breath_owner_step(&st, &in, now + 20000u, &fx);
    CHECK(st.postrun_active);
    CHECK(fx.blower_set && fx.blower_on);
}

/*
 * Contract: Off keeps a boot-permanent driver or owner fault latched, so the next pass adds no duplicate fault and
 * starts no new postrun. Defect: Off cleared the driver latch, the next pass re-latched it, and every Off added a
 * fault history entry and restarted the 60 s postrun. Why no stronger test: test_off_clears_ram_fault covers only a
 * sensor fault, which Off must clear.
 */
static void test_off_keeps_driver_fault(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    uint64_t now = 1000000u;

    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    in.driver_ok = false;
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.safety.latched && st.safety.fault == BREATH_FAULT_DRIVER);
    CHECK(st.fault_seq == 1u && st.postrun_active);
    now += 61000000u; /* The fault postrun finishes. */
    breath_owner_step(&st, &in, now, &fx);
    CHECK(!st.postrun_active);

    breath_owner_set_enabled(&st, false, false, now);
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.safety.latched && st.safety.fault == BREATH_FAULT_DRIVER);
    CHECK(st.fault_seq == 1u);
    CHECK(!st.postrun_active);
    CHECK(fx.blower_set && !fx.blower_on);
}

/*
 * Contract: when the policy wants heat but the owner refuses admission, the owner publishes a visible hold: reason
 * reconnect during the 5 s healthy-data wait of a bound printer, and reason rearm after a removed binding, each with
 * the matching inhibit. Defect: the state showed the policy's heating state while the heater stayed off, so the UI
 * offered no Re-arm action. Why no stronger test: test_report_age_60s_reconnect_5s and test_binding_removed check
 * the heater level only, not the published state.
 */
static void test_admission_refusal_is_visible_hold(void)
{
    breath_owner_state_t st;
    breath_owner_inputs_t in = inputs(25.0, 30.0);
    breath_effects_t fx;
    breath_snapshot_t snap;
    uint64_t now = 1000000u;

    add_abs_print(&in);
    breath_owner_init(&st, now);
    breath_owner_set_mode(&st, BREATH_MODE_ON, true, false, now);
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.policy_out.demand == BREATH_DEMAND_HEAT);
    CHECK(st.op == BREATH_OP_HOLD && st.reason == BREATH_REASON_RECONNECT);
    breath_owner_project(&st, NULL, now, &snap);
    CHECK(snap.have_inhibit && snap.inhibit == BREATH_INHIBIT_CODE_RECONNECT);

    in.printer.bound = false;
    now += 20000u;
    breath_owner_step(&st, &in, now, &fx);
    CHECK(st.binding_block);
    CHECK(st.policy_out.demand == BREATH_DEMAND_HEAT);
    CHECK(st.op == BREATH_OP_HOLD && st.reason == BREATH_REASON_REARM);
    breath_owner_project(&st, NULL, now, &snap);
    CHECK(snap.have_inhibit && snap.inhibit == BREATH_INHIBIT_CODE_REARM);
    CHECK(fx.heater_set && !fx.heater_on);
}

/** A disabled owner can still be cooling. Parser tests cannot see the live outputs. */
static void test_map_admission(void)
{
    breath_owner_state_t st = {0};
    CHECK(breath_owner_can_map(&st));
    st.enabled = true;
    CHECK(!breath_owner_can_map(&st));
    st.enabled = false;
    st.heater_cmd = true;
    CHECK(!breath_owner_can_map(&st));
    st.heater_cmd = false;
    st.blower_cmd = true;
    CHECK(!breath_owner_can_map(&st));
    st.blower_cmd = false;
    st.postrun_active = true;
    CHECK(!breath_owner_can_map(&st));
    st.postrun_active = false;
    st.inputs.ota_active = true;
    CHECK(!breath_owner_can_map(&st));
}

int main(void)
{
    RUN(test_map_admission);
    RUN(test_heat_envelope_causes);
    RUN(test_stalled_lease);
    RUN(test_isr_record);
    RUN(test_report_age_60s_reconnect_5s);
    RUN(test_explicit_start_clears_job_block);
    RUN(test_arm_refused);
    RUN(test_driver_fault_keeps_cooling);
    RUN(test_binding_removed);
    RUN(test_printer_error_fold);
    RUN(test_ota_failure_stays_off);
    RUN(test_dry_start_idempotent);
    RUN(test_leave_dry);
    RUN(test_enable_keeps_mode);
    RUN(test_boot_auto_enabled_waits_for_print);
    RUN(test_restart_keeps_state);
    RUN(test_postrun_fixed_60s);
    RUN(test_off_clears_ram_fault);
    RUN(test_new_enable_requires_new_prerun);
    RUN(test_mode_request_honors_enable_false);
    RUN(test_printer_hold_ten_passes);
    RUN(test_mode_off_keeps_selected);
    RUN(test_dry_deadline_is_normal_stop);
    RUN(test_dry_expiry_before_mode_change);
    RUN(test_dry_deadline_rejects_unexpected_stop);
    RUN(test_repeated_failure_keeps_postrun_finished);
    RUN(test_panel_hotspot_and_leds);
    RUN(test_panel_power_off);
    RUN(test_owner_project);
    RUN(test_snapshot_changed);
    RUN(test_batch_check_refuses_without_commit);
    RUN(test_batch_check_accepts_dry_start);
    RUN(test_batch_check_refuses_dry_start_outside_dry);
    RUN(test_batch_check_stops_at_first_refusal);
    RUN(test_dry_start_requires_enabled);
    RUN(test_isr_second_record_and_future_time);
    RUN(test_off_keeps_driver_fault);
    RUN(test_admission_refusal_is_visible_hold);
    REPORT();
}
