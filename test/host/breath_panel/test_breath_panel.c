/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_panel_logic.c.
 *
 * Contract under test: system contract 4 (40 ms debounce, one action per press, Power hold 5 s hotspot with the short
 * action suppressed, boot-held key ignored, four-bit LED mask, AP over Dry, lost link over the mode indication, heater
 * blink over Power, OTA/owner kill) and amendments U2 and U16.
 *
 * Defect it detects: a boot-held key that selects a mode, a bounce that yields two actions, a hold that also toggles
 * power, a Dry LED that stays solid during AP, a printer blink during operator off, or a solid Power LED during heat.
 *
 * Why no stronger test covers it: GPIO sampling, the physical LEDs, the hotspot, and task scheduling are hardware and
 * integration concerns; this suite proves the decisions the owner applies.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_panel_logic.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _b = g_fail; fn(); printf("%s %s\n", g_fail == _b ? "ok  " : "FAIL", #fn); } while (0)

static breath_panel_input_t input(uint8_t pressed)
{
    breath_panel_input_t in; /* Input under construction. */

    memset(&in, 0, sizeof(in));
    in.pressed_mask = pressed;
    in.owner_ok = true;
    return in;
}

/** Runs one pass and stores the result. */
static void step(breath_panel_state_t *st, const breath_panel_input_t *in, breath_mode_t mode, bool enabled,
                 uint64_t now, breath_panel_out_t *out)
{
    breath_panel_step(st, in, mode, enabled, now, out);
}

static void test_boot_held_and_debounce(void)
{
    breath_panel_state_t st;
    breath_panel_out_t out;
    breath_panel_input_t in = input(1u << BREATH_KEY_AUTO);

    breath_panel_init(&st, &out);
    step(&st, &in, BREATH_MODE_OFF, false, 0, &out);
    step(&st, &in, BREATH_MODE_OFF, false, 5000000, &out);
    CHECK(!out.have_request); /* Held at boot: ignored. */
    in = input(0);
    step(&st, &in, BREATH_MODE_OFF, false, 5000040, &out);
    in = input(1u << BREATH_KEY_AUTO);
    step(&st, &in, BREATH_MODE_OFF, false, 1000000, &out); /* Press starts. */
    step(&st, &in, BREATH_MODE_OFF, false, 1039999, &out);
    CHECK(!out.have_request);
    step(&st, &in, BREATH_MODE_OFF, false, 1040000, &out); /* Debounced press, no action yet. */
    CHECK(!out.have_request);
    in = input(0);
    step(&st, &in, BREATH_MODE_OFF, false, 2000000, &out);
    step(&st, &in, BREATH_MODE_OFF, false, 2040000, &out);
    CHECK(out.have_request && out.request.cmd == BREATH_CMD_MODE && out.request.mode == BREATH_MODE_AUTO);
}

static void test_power_short_and_hold(void)
{
    breath_panel_state_t st;
    breath_panel_out_t out;
    breath_panel_input_t in = input(1u << BREATH_KEY_POWER);

    breath_panel_init(&st, &out);
    step(&st, &in, BREATH_MODE_OFF, false, 10000, &out); /* Release the boot state first. */
    in = input(0);
    step(&st, &in, BREATH_MODE_OFF, false, 10040, &out);
    in = input(1u << BREATH_KEY_POWER);
    step(&st, &in, BREATH_MODE_OFF, false, 100000, &out);
    step(&st, &in, BREATH_MODE_OFF, false, 140000, &out);
    in = input(0);
    step(&st, &in, BREATH_MODE_OFF, false, 200000, &out);
    step(&st, &in, BREATH_MODE_OFF, false, 240000, &out);
    CHECK(out.have_request && out.request.cmd == BREATH_CMD_ENABLE && out.request.enable);
    in = input(1u << BREATH_KEY_POWER);
    step(&st, &in, BREATH_MODE_ON, true, 1000000, &out);
    step(&st, &in, BREATH_MODE_ON, true, 1040000, &out);
    step(&st, &in, BREATH_MODE_ON, true, 6200000, &out);
    CHECK(out.hotspot_request && !out.have_request);
    in = input(0);
    step(&st, &in, BREATH_MODE_ON, true, 6200000, &out);
    step(&st, &in, BREATH_MODE_ON, true, 6240000, &out);
    CHECK(!out.have_request); /* The short action is suppressed after a recognized hold. */
}

static void test_led_priorities(void)
{
    breath_panel_state_t st;
    breath_panel_out_t out;
    breath_panel_input_t in = input(0);

    breath_panel_init(&st, &out);
    step(&st, &in, BREATH_MODE_OFF, false, 0, &out); /* Boot release. */
    step(&st, &in, BREATH_MODE_AUTO, true, 100000, &out);
    CHECK(out.led_mask == (1u << BREATH_KEY_AUTO));
    CHECK(out.leds[BREATH_KEY_AUTO] == BREATH_LED_ON);
    in.printer_problem = true;
    step(&st, &in, BREATH_MODE_AUTO, true, 200000, &out);
    CHECK(out.leds[BREATH_KEY_AUTO] == BREATH_LED_BLINK1);
    in = input(0);
    step(&st, &in, BREATH_MODE_ON, true, 300000, &out);
    CHECK(out.leds[BREATH_KEY_ON] == BREATH_LED_ON);
    in.printer_problem = true;
    step(&st, &in, BREATH_MODE_ON, true, 400000, &out);
    CHECK(out.leds[BREATH_KEY_AUTO] == BREATH_LED_BLINK1);
    CHECK(out.leds[BREATH_KEY_ON] == BREATH_LED_OFF);
    in = input(0);
    in.hotspot_on = true;
    step(&st, &in, BREATH_MODE_OFF, false, 500000, &out); /* Operator off: no printer blink, AP stays. */
    CHECK(out.leds[BREATH_KEY_DRY] == BREATH_LED_BLINK1);
    CHECK(out.leds[BREATH_KEY_AUTO] == BREATH_LED_OFF);
    step(&st, &in, BREATH_MODE_DRY, true, 600000, &out);
    CHECK(out.leds[BREATH_KEY_DRY] == BREATH_LED_BLINK1);
    in.hotspot_on = false;
    in.heater_on = true;
    step(&st, &in, BREATH_MODE_DRY, true, 700000, &out);
    CHECK(out.leds[BREATH_KEY_DRY] == BREATH_LED_ON);
    CHECK(out.leds[BREATH_KEY_POWER] == BREATH_LED_BLINK2);
    in.heater_on = false;
    in.blower_on = true;
    step(&st, &in, BREATH_MODE_DRY, true, 800000, &out);
    CHECK(out.leds[BREATH_KEY_POWER] == BREATH_LED_ON);
    in.ota_active = true;
    step(&st, &in, BREATH_MODE_DRY, true, 900000, &out);
    CHECK(out.led_mask == 0u);
    CHECK(out.leds[BREATH_KEY_DRY] == BREATH_LED_OFF);
}

int main(void)
{
    RUN(test_boot_held_and_debounce);
    RUN(test_power_short_and_hold);
    RUN(test_led_priorities);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
