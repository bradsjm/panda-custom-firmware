/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_panel_logic.c.
 *
 * Contract under test: system contract 4 (40 ms debounce, one action per press, Power hold 5 s hotspot with the short
 * action suppressed, boot-held key ignored, the four LED states, AP over Dry, lost link over the mode indication,
 * heater blink over Power, OTA/owner kill) and amendments U2 and U16.
 *
 * Defect it detects: a boot-held key that selects a mode, a bounce that yields two actions, a hold that also toggles
 * power, a Dry LED that stays solid during AP, a printer blink during operator off, a hot-spot blink lost to the
 * printer rule, or a solid Power LED during heat.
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

/** Returns the LED input of one case: Auto, enabled, and a healthy owner. */
static breath_panel_led_input_t led_input(breath_mode_t mode, bool enabled)
{
    breath_panel_led_input_t in; /* Input under construction. */

    memset(&in, 0, sizeof(in));
    in.mode = mode;
    in.enabled = enabled;
    in.owner_ok = true;
    return in;
}

static void test_boot_held_and_debounce(void)
{
    breath_panel_state_t st;
    breath_panel_out_t out;

    breath_panel_init(&st, &out);
    breath_panel_step(&st, 1u << BREATH_KEY_AUTO, false, 0, &out);
    breath_panel_step(&st, 1u << BREATH_KEY_AUTO, false, 5000000, &out);
    CHECK(!out.have_request); /* Held at boot: ignored. */
    breath_panel_step(&st, 0, false, 5000040, &out);
    breath_panel_step(&st, 1u << BREATH_KEY_AUTO, false, 1000000, &out); /* Press starts. */
    breath_panel_step(&st, 1u << BREATH_KEY_AUTO, false, 1039999, &out);
    CHECK(!out.have_request);
    breath_panel_step(&st, 1u << BREATH_KEY_AUTO, false, 1040000, &out); /* Debounced press, no action yet. */
    CHECK(!out.have_request);
    breath_panel_step(&st, 0, false, 2000000, &out);
    breath_panel_step(&st, 0, false, 2040000, &out);
    CHECK(out.have_request && out.request.cmd == BREATH_CMD_MODE && out.request.mode == BREATH_MODE_AUTO);
}

static void test_power_short_and_hold(void)
{
    breath_panel_state_t st;
    breath_panel_out_t out;

    breath_panel_init(&st, &out);
    breath_panel_step(&st, 1u << BREATH_KEY_POWER, false, 10000, &out); /* Release the boot state first. */
    breath_panel_step(&st, 0, false, 10040, &out);
    breath_panel_step(&st, 1u << BREATH_KEY_POWER, false, 100000, &out);
    breath_panel_step(&st, 1u << BREATH_KEY_POWER, false, 140000, &out);
    breath_panel_step(&st, 0, false, 200000, &out);
    breath_panel_step(&st, 0, false, 240000, &out);
    CHECK(out.have_request && out.request.cmd == BREATH_CMD_ENABLE && out.request.enable);
    breath_panel_step(&st, 1u << BREATH_KEY_POWER, true, 1000000, &out);
    breath_panel_step(&st, 1u << BREATH_KEY_POWER, true, 1040000, &out);
    breath_panel_step(&st, 1u << BREATH_KEY_POWER, true, 6200000, &out);
    CHECK(out.hotspot_request && !out.have_request);
    breath_panel_step(&st, 0, true, 6200000, &out);
    breath_panel_step(&st, 0, true, 6240000, &out);
    CHECK(!out.have_request); /* The short action is suppressed after a recognized hold. */
}

static void test_led_priorities(void)
{
    breath_panel_led_input_t in = led_input(BREATH_MODE_AUTO, true);
    breath_led_state_t leds[BREATH_KEY_COUNT];

    breath_panel_leds(&in, leds);
    CHECK(leds[BREATH_KEY_AUTO] == BREATH_LED_ON);
    CHECK(leds[BREATH_KEY_ON] == BREATH_LED_OFF);
    CHECK(leds[BREATH_KEY_DRY] == BREATH_LED_OFF);
    CHECK(leds[BREATH_KEY_POWER] == BREATH_LED_OFF);

    in.printer_problem = true;
    breath_panel_leds(&in, leds);
    CHECK(leds[BREATH_KEY_AUTO] == BREATH_LED_BLINK1);
    CHECK(leds[BREATH_KEY_ON] == BREATH_LED_OFF);
    CHECK(leds[BREATH_KEY_DRY] == BREATH_LED_OFF);
    CHECK(leds[BREATH_KEY_POWER] == BREATH_LED_OFF);

    in = led_input(BREATH_MODE_ON, true);
    breath_panel_leds(&in, leds);
    CHECK(leds[BREATH_KEY_ON] == BREATH_LED_ON);
    in.printer_problem = true;
    breath_panel_leds(&in, leds);
    CHECK(leds[BREATH_KEY_AUTO] == BREATH_LED_BLINK1);
    CHECK(leds[BREATH_KEY_ON] == BREATH_LED_OFF);

    /* Operator off: no printer blink, the hotspot still blinks the Dry LED. */
    in = led_input(BREATH_MODE_OFF, false);
    in.printer_problem = true;
    in.hotspot_on = true;
    breath_panel_leds(&in, leds);
    CHECK(leds[BREATH_KEY_DRY] == BREATH_LED_BLINK1);
    CHECK(leds[BREATH_KEY_AUTO] == BREATH_LED_OFF);

    /* Dry with the hotspot: blink over the solid mode LED. */
    in = led_input(BREATH_MODE_DRY, true);
    in.hotspot_on = true;
    breath_panel_leds(&in, leds);
    CHECK(leds[BREATH_KEY_DRY] == BREATH_LED_BLINK1);

    /* The printer rule of the enabled state runs after the hotspot rule, so it clears the Dry blink. */
    in.printer_problem = true;
    breath_panel_leds(&in, leds);
    CHECK(leds[BREATH_KEY_AUTO] == BREATH_LED_BLINK1);
    CHECK(leds[BREATH_KEY_DRY] == BREATH_LED_OFF);

    /* Dry without the hotspot and with heat: solid Dry and a 2 Hz Power blink. */
    in = led_input(BREATH_MODE_DRY, true);
    in.heater_on = true;
    breath_panel_leds(&in, leds);
    CHECK(leds[BREATH_KEY_DRY] == BREATH_LED_ON);
    CHECK(leds[BREATH_KEY_POWER] == BREATH_LED_BLINK2);

    /* Blower without heat: solid Power. */
    in = led_input(BREATH_MODE_DRY, true);
    in.blower_on = true;
    breath_panel_leds(&in, leds);
    CHECK(leds[BREATH_KEY_POWER] == BREATH_LED_ON);

    /* OTA and a missing owner clear every LED. */
    in = led_input(BREATH_MODE_DRY, true);
    in.heater_on = true;
    in.ota_active = true;
    breath_panel_leds(&in, leds);
    CHECK(leds[BREATH_KEY_AUTO] == BREATH_LED_OFF);
    CHECK(leds[BREATH_KEY_ON] == BREATH_LED_OFF);
    CHECK(leds[BREATH_KEY_DRY] == BREATH_LED_OFF);
    CHECK(leds[BREATH_KEY_POWER] == BREATH_LED_OFF);
    in = led_input(BREATH_MODE_DRY, true);
    in.owner_ok = false;
    breath_panel_leds(&in, leds);
    CHECK(leds[BREATH_KEY_DRY] == BREATH_LED_OFF);

    /* A NULL input is all off. */
    memset(leds, 0xA5, sizeof(leds));
    breath_panel_leds(NULL, leds);
    CHECK(leds[BREATH_KEY_AUTO] == BREATH_LED_OFF && leds[BREATH_KEY_POWER] == BREATH_LED_OFF);
}

int main(void)
{
    RUN(test_boot_held_and_debounce);
    RUN(test_power_short_and_hold);
    RUN(test_led_priorities);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
