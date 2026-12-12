/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_policy.c.
 *
 * Contract under test: system contract 2.1-2.4 and 2.6 (mode priority, Auto triggers with 2 C hysteresis, class
 * policy, effective target, holds, purge, drying timer). Amendments U4 and U7 also apply.
 *
 * Defect it detects: a policy that heats in off, heats without a printer or an active job in Auto, loses the 2 C
 * hysteresis, heats a filter-only or unknown material, restarts a purge on a repeated pass, extends the drying
 * timer, heats through pause/link/error or a stale measured bed, drops a material lock while the bed is stale,
 * or drops the re-arm hold after a second error of a re-armed job. Only this suite follows the same policy state
 * across bed expiry and a material change.
 *
 * Why no stronger test covers it: the policy reads copied values and cannot observe the actual SSR, admittance of
 * the output owner, relay handover, or a real printer. Those remain integration and hardware checks.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_policy.h"

#include "test.h"

/** Returns the default settings of contract 2.2. */
static breath_settings_t default_settings(void)
{
    breath_settings_t s; /* Settings under construction. */
    static const int8_t targets[BREATH_MATERIAL_CLASS_COUNT] = {35, 40, 35, 45, 45, 55, 50, 40};
    static const bool heat[BREATH_MATERIAL_CLASS_COUNT] = {false, false, false, true, true, true, true, false};

    memset(&s, 0, sizeof(s));
    s.version = 1;
    s.target_c = 55;
    s.filter_trig_c = 30;
    s.heat_trig_c = 70;
    s.dry.preset = BREATH_DRY_PLA;
    s.dry.custom_c = 50;
    s.dry.custom_h = 6;
    s.purge_s = 300;
    s.filter_life_h = 300;
    for (unsigned i = 0; i < BREATH_MATERIAL_CLASS_COUNT; i++) {
        s.classes[i].heat = heat[i];
        s.classes[i].target_c = targets[i];
    }
    return s;
}

/** Returns a live printer with an active ABS job and a hot bed. */
static breath_printer_view_t abs_print(void)
{
    breath_printer_view_t p; /* Printer view under construction. */

    memset(&p, 0, sizeof(p));
    p.bound = true;
    p.live = true;
    p.job_active = true;
    p.job_gen = 7;
    p.bed_c = 80.0f;
    p.meta = BREATH_META_OK;
    strcpy(p.job, "part.gcode");
    strcpy(p.material, "ABS");
    p.phase.state = BREATH_FIELD_FRESH;
    p.bed.state = BREATH_FIELD_FRESH;
    p.tray.state = BREATH_FIELD_FRESH;
    p.material_field.state = BREATH_FIELD_FRESH;
    return p;
}

static void test_off_and_no_printer(void)
{
    breath_policy_state_t st;
    breath_policy_out_t out;
    breath_settings_t s = default_settings();
    breath_printer_view_t p = abs_print();

    breath_policy_init(&st, &out);
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_OFF, true, 0, &st, &out) == BREATH_OP_OFF);
    CHECK(out.demand == BREATH_DEMAND_NONE && out.reason == BREATH_REASON_USER);
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, false, 0, &st, &out) == BREATH_OP_OFF);
    p.bound = false;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_AUTO_WAIT);
    CHECK(out.reason == BREATH_REASON_NO_PRINTER);
    CHECK(out.inhibit == BREATH_INHIBIT_CODE_NO_PRINTER);
    /* On and Dry remain available without a printer. */
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_ON, true, 0, &st, &out) == BREATH_OP_HEATING);
    CHECK(out.demand == BREATH_DEMAND_HEAT && out.target_c == 55 && out.src == BREATH_TARGET_SHARED);
}

static void test_auto_trigger_and_hysteresis(void)
{
    breath_policy_state_t st;
    breath_policy_out_t out;
    breath_settings_t s = default_settings();
    breath_printer_view_t p = abs_print();

    breath_policy_init(&st, &out);
    p.bed_c = 71.0f; /* Above the heater trigger. */
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.op == BREATH_OP_HEATING && out.demand == BREATH_DEMAND_HEAT);
    CHECK(out.target_c == 45 && out.src == BREATH_TARGET_CLASS);
    p.bed_c = 69.0f; /* Inside the 2 C band: the prior heat demand holds. */
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_HEAT);
    breath_policy_init(&st, &out);
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_FILTER && out.reason == BREATH_REASON_BELOW_HEAT);
    p.bed_c = 28.5f; /* Filter trigger 30, release below 28. */
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_FILTER);
    p.bed_c = 27.9f;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_NONE && out.op == BREATH_OP_AUTO_WAIT);
}

/** Bed expiry inhibits only Auto heat, not filtration, material observation or manual heating. */
static void test_bed_expiry(void)
{
    breath_policy_state_t st;
    breath_policy_out_t out;
    breath_settings_t s = default_settings();
    breath_printer_view_t p = abs_print();

    breath_policy_init(&st, &out);
    p.bed.age_s = 59;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 59000000, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_HEAT);
    p.bed.age_s = 60;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 60000000, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_FILTER && out.reason == BREATH_REASON_STALE);
    CHECK(out.has_inhibit && out.inhibit == BREATH_INHIBIT_CODE_STALE);
    breath_policy_step(&s, &p, NULL, BREATH_MODE_ON, true, 60000000, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_HEAT);
    strcpy(p.material, "PLA");
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 61000000, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_FILTER && out.reason == BREATH_REASON_MATERIAL_OFF);
    strcpy(p.material, "ABS");
    p.bed.age_s = 0;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 62000000, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_FILTER && out.reason == BREATH_REASON_JOB_LOCK);
}

static void test_material_policy(void)
{
    breath_policy_state_t st;
    breath_policy_out_t out;
    breath_settings_t s = default_settings();
    breath_printer_view_t p = abs_print();

    breath_policy_init(&st, &out);
    strcpy(p.material, "PLA Basic");
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_FILTER);
    CHECK(out.reason == BREATH_REASON_MATERIAL_OFF);
    CHECK(out.inhibit == BREATH_INHIBIT_CODE_MATERIAL_OFF);
    p.material[0] = '\0';
    p.job_gen++; /* A new job: the material set restarts. */
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.reason == BREATH_REASON_MATERIAL_UNKNOWN);
    strcpy(p.material, "FILLED ABS");
    p.job_gen++;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_HEAT && out.target_c == 45);
    /* Contract: the policy publishes the active class and class target for the native material view. Defect: the
     * native snapshot showed the default PLA class while ABS heat was running. Why no stronger test: this is the
     * pure policy output; the native serializer is covered by the native suite. */
    CHECK(out.cls == BREATH_CLASS_ABS);
    CHECK(out.cls_valid);
    CHECK(out.cls_target_c == 45);
    /* Contract: Auto heats to the configured material target only; the On target does not limit it. Defect: a lower
     * On target silently lowered Auto heat, or an On target of 0 stopped Auto heat. Why no stronger test: the
     * policy is the only place that chooses the Auto target. */
    s.target_c = 35;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_HEAT && out.target_c == 45);
    CHECK(out.cls_target_c == 45);
    s.target_c = 0;
    p.job_gen++;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_HEAT && out.target_c == 45);
    p.meta = BREATH_META_MISSING;
    s.target_c = 55;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.reason == BREATH_REASON_OLD_RELAY);
}

static void test_holds(void)
{
    breath_policy_state_t st;
    breath_policy_out_t out;
    breath_settings_t s = default_settings();
    breath_printer_view_t p = abs_print();

    breath_policy_init(&st, &out);
    p.paused = true;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_HOLD);
    CHECK(out.reason == BREATH_REASON_PAUSE && out.inhibit == BREATH_INHIBIT_CODE_PAUSE);
    p.paused = false;
    p.live = false;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_HOLD);
    CHECK(out.reason == BREATH_REASON_LINK && out.inhibit == BREATH_INHIBIT_CODE_LINK);
    p.bed.state = BREATH_FIELD_STALE;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_HOLD);
    CHECK(out.reason == BREATH_REASON_STALE && out.inhibit == BREATH_INHIBIT_CODE_STALE);
    p.bed.state = BREATH_FIELD_FRESH;
    p.live = true;
    p.phase.state = BREATH_FIELD_UNCONFIRMED;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_HOLD);
    CHECK(out.reason == BREATH_REASON_RECONNECT && out.inhibit == BREATH_INHIBIT_CODE_RECONNECT);
    p.phase.state = BREATH_FIELD_FRESH;
    p.error = true;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_HOLD);
    CHECK(out.reason == BREATH_REASON_ERROR && out.inhibit == BREATH_INHIBIT_CODE_ERROR);
    p.error = false;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_HOLD);
    CHECK(out.reason == BREATH_REASON_REARM && out.inhibit == BREATH_INHIBIT_CODE_REARM);
    breath_policy_rearm(&st);
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_HEATING);
    /* A second error of the same job after the re-arm asserts the re-arm hold again once it clears. */
    p.error = true;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_HOLD);
    p.error = false;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_HOLD);
    CHECK(out.reason == BREATH_REASON_REARM && out.inhibit == BREATH_INHIBIT_CODE_REARM);
}

/*
 * Contract: an idle printer owns the Auto pass whatever the material metadata says, so a Finished or boot-time idle
 * printer reports idle and can purge a job that armed the purge. Defect: an unknown-material or old-relay check that
 * runs first reports a filter inhibit on an idle printer and skips the post-print purge. Why no stronger test: the
 * purge test starts from a healthy metadata job and the material test keeps the job active, so neither covers the
 * idle printer with unknown metadata.
 */
static void test_auto_idle_before_material(void)
{
    breath_policy_state_t st;
    breath_policy_out_t out;
    breath_settings_t s = default_settings();
    breath_printer_view_t p = abs_print();

    breath_policy_init(&st, &out);
    p.job_active = false;
    p.meta = BREATH_META_UNKNOWN;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.op == BREATH_OP_AUTO_WAIT && out.reason == BREATH_REASON_IDLE);
    CHECK(out.has_inhibit == false);

    /* An active job with unknown material reports the filter inhibit and arms the purge. */
    breath_policy_init(&st, &out);
    p.job_active = true;
    p.bed_c = 80.0f;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_FILTER);
    CHECK(out.reason == BREATH_REASON_MATERIAL_UNKNOWN);
    CHECK(out.inhibit == BREATH_INHIBIT_CODE_MATERIAL_UNKNOWN);
    CHECK(st.purge_armed);

    /* The job ends: the armed purge runs even though the material stays unknown. */
    p.job_active = false;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 1000000, &st, &out) == BREATH_OP_PURGE);
    CHECK(out.purge_started && out.reason == BREATH_REASON_PURGE);
    CHECK(st.purge_running && st.purge_end_us == 1000000u + 300000000ull);
}

/*
 * Contract: the Dry-mode decision takes its target from breath_dry_target_c, the only preset mapping: a custom
 * preset heats to its own custom temperature, and a NULL preset has no target. The PLA and PETG preset values are
 * covered through the Dry decision in test_dry and through the owner's projected drying view. Defect: a Dry-mode path
 * with its own preset mapping that ignores the custom temperature, or a custom preset that returns a fixed value. Why
 * no stronger test: this suite links only breath_policy.c and test_dry uses the default PLA preset, so only a
 * non-default custom value separates the helper from the decision.
 */
static void test_dry_target(void)
{
    breath_dry_settings_t dry;                /* Preset under test. */
    breath_policy_state_t st;                 /* Dry-mode policy state. */
    breath_policy_out_t out;                  /* Dry-mode decision. */
    breath_settings_t s = default_settings(); /* Settings with a custom drying target. */

    memset(&dry, 0, sizeof(dry));
    dry.custom_c = 47;
    dry.preset = BREATH_DRY_CUSTOM;
    CHECK(breath_dry_target_c(&dry) == 47);
    dry.custom_c = 41; /* A second custom value: a mapping that returns a constant fails one of the two. */
    CHECK(breath_dry_target_c(&dry) == 41);
    CHECK(breath_dry_target_c(NULL) == 0);

    /* The Dry-mode decision, not only the helper, takes the custom target. */
    s.dry.preset = BREATH_DRY_CUSTOM;
    s.dry.custom_c = 47;
    breath_policy_init(&st, &out);
    st.dry_running = true; /* A running timer admits heat. */
    st.dry_end_us = 10000000u;
    CHECK(breath_policy_step(&s, NULL, NULL, BREATH_MODE_DRY, true, 1000000u, &st, &out) == BREATH_OP_HEATING);
    CHECK(out.target_c == 47 && out.src == BREATH_TARGET_DRY && out.demand == BREATH_DEMAND_HEAT);
}

/** A printer hold drops the held output target and the demand; no session target survives. */
static void test_hold_drops_demand(void)
{
    breath_policy_state_t st;
    breath_policy_out_t out;
    breath_settings_t s = default_settings();
    breath_printer_view_t p = abs_print();

    breath_policy_init(&st, &out);
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_HEAT);
    CHECK(out.target_c == 45);
    p.paused = true;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.op == BREATH_OP_HOLD && out.reason == BREATH_REASON_PAUSE);
    CHECK(out.target_c == 0);
    CHECK(out.demand == BREATH_DEMAND_FILTER); /* The measured-bed filter demand survives the hold. */
    /* On: the shared target is the held target during a link hold. */
    p.paused = false;
    p.live = false;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_ON, true, 0, &st, &out);
    CHECK(out.reason == BREATH_REASON_LINK);
    CHECK(out.target_c == 55);
}

static void test_dry(void)
{
    breath_policy_state_t st;
    breath_policy_out_t out;
    breath_settings_t s = default_settings();
    uint64_t end; /* Drying deadline. */

    breath_policy_init(&st, &out);
    CHECK(breath_policy_step(&s, NULL, NULL, BREATH_MODE_DRY, true, 0, &st, &out) == BREATH_OP_HOLD);
    CHECK(out.reason == BREATH_REASON_DRY_READY);
    st.dry_running = true;
    st.dry_end_us = 43200000000ull;
    end = st.dry_end_us;
    CHECK(breath_policy_step(&s, NULL, NULL, BREATH_MODE_DRY, true, 1000000, &st, &out) == BREATH_OP_HEATING);
    CHECK(out.target_c == 55 && out.src == BREATH_TARGET_DRY && st.dry_end_us == end);
    CHECK(breath_policy_step(&s, NULL, NULL, BREATH_MODE_DRY, true, 43199999999ull, &st, &out) == BREATH_OP_HEATING);
    CHECK(st.dry_end_us == end); /* A repeated pass never extends the timer. */
    CHECK(breath_policy_step(&s, NULL, NULL, BREATH_MODE_DRY, true, 43200000000ull, &st, &out) == BREATH_OP_HOLD);
    CHECK(out.reason == BREATH_REASON_DRY_DONE && !st.dry_running);
}

static void test_purge(void)
{
    breath_policy_state_t st;
    breath_policy_out_t out;
    breath_settings_t s = default_settings();
    breath_printer_view_t p = abs_print();
    uint64_t end; /* Purge deadline. */

    breath_policy_init(&st, &out);
    p.job_active = false; /* Boot-time Finished must not purge. */
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(!out.purge_started && out.op == BREATH_OP_AUTO_WAIT);
    p.job_active = true;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 1, &st, &out);
    p.job_active = false;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 2, &st, &out) == BREATH_OP_PURGE);
    CHECK(out.purge_started && out.demand == BREATH_DEMAND_FILTER);
    end = st.purge_end_us;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 1000000, &st, &out);
    CHECK(st.purge_end_us == end);
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, end, &st, &out) == BREATH_OP_AUTO_WAIT);
    CHECK(out.purge_ended && !st.purge_running);
}

int main(void)
{
    RUN(test_off_and_no_printer);
    RUN(test_auto_trigger_and_hysteresis);
    RUN(test_bed_expiry);
    RUN(test_material_policy);
    RUN(test_holds);
    RUN(test_hold_drops_demand);
    RUN(test_dry);
    RUN(test_purge);
    RUN(test_auto_idle_before_material);
    RUN(test_dry_target);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
