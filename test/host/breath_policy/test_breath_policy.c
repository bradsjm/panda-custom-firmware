/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_policy.c.
 *
 * Contract under test: system contract 2.1-2.4 and 2.6 (mode priority, Auto triggers with 2 C hysteresis, class
 * policy, effective target, holds, purge, drying timer). The forced-heating session limit is removed: the stored
 * session_h field never changes a demand. Amendments U4 and U7 also apply.
 *
 * Defect it detects: a policy that heats in off, heats without a printer or an active job in Auto, loses the 2 C
 * hysteresis, heats a filter-only or unknown material, restarts a purge on a repeated pass, extends the drying
 * timer, heats through pause/link/error, or brings back a session limit from the stored settings.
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

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _b = g_fail; fn(); printf("%s %s\n", g_fail == _b ? "ok  " : "FAIL", #fn); } while (0)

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
    s.session_h = 8;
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
    s.target_c = 35; /* The shared target caps the class target. */
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.target_c == 35);
    CHECK(out.cls_target_c == 35);
    s.target_c = 0; /* Zero disables heat but keeps filtration. */
    p.job_gen++;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.demand == BREATH_DEMAND_FILTER);
    CHECK(out.reason == BREATH_REASON_TARGET_ZERO);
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
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.op == BREATH_OP_HOLD && out.reason == BREATH_REASON_PAUSE);
    CHECK(out.inhibit == BREATH_INHIBIT_CODE_PAUSE);
    p.paused = false;
    p.live = false;
    breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out);
    CHECK(out.reason == BREATH_REASON_LINK);
    p.live = true;
    p.error = true;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_HOLD);
    CHECK(out.reason == BREATH_REASON_ERROR);
    p.error = false;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_HOLD);
    CHECK(out.reason == BREATH_REASON_REARM);
    breath_policy_rearm(&st);
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_AUTO, true, 0, &st, &out) == BREATH_OP_HEATING);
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

/** The stored session_h field never limits forced heating. */
static void test_no_session_limit(void)
{
    breath_policy_state_t st;
    breath_policy_out_t out;
    breath_settings_t s = default_settings();
    breath_printer_view_t p = abs_print();

    breath_policy_init(&st, &out);
    s.session_h = 1;
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_ON, true, 0, &st, &out) == BREATH_OP_HEATING);
    CHECK(out.demand == BREATH_DEMAND_HEAT);
    /* Twenty-five hours later the same settings still demand heat; no cap state exists. */
    CHECK(breath_policy_step(&s, &p, NULL, BREATH_MODE_ON, true, 90000000000ull, &st, &out) == BREATH_OP_HEATING);
    CHECK(out.demand == BREATH_DEMAND_HEAT && out.reason == BREATH_REASON_RISING);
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
    RUN(test_material_policy);
    RUN(test_holds);
    RUN(test_hold_drops_demand);
    RUN(test_no_session_limit);
    RUN(test_dry);
    RUN(test_purge);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
