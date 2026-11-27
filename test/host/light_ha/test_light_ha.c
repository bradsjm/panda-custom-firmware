/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Contract: a Home Assistant light brightness command writes the master light.brightness in every mode and leaves
 * the music profile untouched; a mode command whose source and mode pair the settings codec refuses, and a color
 * command for a printer source, make the light mutator refuse its candidate. The HA state reports the master
 * brightness.
 *
 * Defect that makes this suite fail: music-mode brightness writes music.brightness, so Home Assistant and the web UI
 * disagree about the master brightness; or the handler accepts a command that the source rule refuses, or writes the
 * record around the settings store.
 *
 * The settings store is stubbed here: pd_settings_update() copies the record, runs the light mutator, and keeps the
 * candidate only when the mutator accepts it. This suite therefore proves the light mutator decisions, not the
 * store's commit and rollback. That contract is covered by test/host/settings test_mutator_refusal, which injects a
 * mutator that edits its candidate and refuses it.
 *
 * Why no stronger test covers it: test/host/light_docs compares complete documents for one fixture and never runs
 * the HA command path or its refusals. This suite drives pd_ext_ha_command() against the real light HA handlers and
 * the real settings codec.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "pd.h"
#include "pd_ext.h"
#include "test_hooks.h"

static int g_checks;

#define CHECK(c) do { g_checks++; if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* Builds a source-none music-mode record with the given master and music brightness. */
static pd_settings_t music_record(uint8_t master, uint8_t music_brightness)
{
    pd_settings_t s;

    memset(&s, 0, sizeof(s));
    s.printer.source = PD_SRC_NONE;
    s.light.power = true;
    s.light.mode = PD_MODE_MUSIC;
    s.light.brightness = master;
    s.light.led_count = 25;
    s.light.current_ma = 600;
    s.light.music.brightness = music_brightness;
    s.light.music.speed = 50;
    s.light.music.sensitivity = 50;
    s.light.music.color = (pd_rgb_t){0x11, 0x22, 0x33};
    s.light.manual.color = (pd_rgb_t){0x44, 0x55, 0x66};
    s.light.state[PD_ST_IDLE].brightness = 40;
    return s;
}

/* Builds a valid printer-mode record for a Bambu source. */
static pd_settings_t printer_record(void)
{
    pd_settings_t s;

    memset(&s, 0, sizeof(s));
    s.printer.source = PD_SRC_BAMBU;
    s.light.power = true;
    s.light.mode = PD_MODE_PRINTER;
    s.light.brightness = 50;
    s.light.led_count = 25;
    s.light.current_ma = 600;
    s.light.manual.color = (pd_rgb_t){0x44, 0x55, 0x66};
    s.light.music.color = (pd_rgb_t){0x11, 0x22, 0x33};
    return s;
}

/* Sends one HA command and returns the stored record after it. */
static pd_settings_t send_command(const char *suffix, const char *payload)
{
    pd_settings_t after;

    CHECK(pd_ext_ha_command(suffix, payload, strlen(payload)));
    pd_settings_get(&after);
    return after;
}

/* Returns the reported HA brightness number, or -1 when the member is absent. */
static int ha_brightness(const pd_settings_t *s)
{
    pd_ext_ha_capture_t capture;
    cJSON *root = cJSON_CreateObject();
    cJSON *item;
    int value = -1;

    CHECK(root != NULL);
    memset(&capture, 0, sizeof(capture));
    pd_ext_ha_capture(&capture, s);
    CHECK(pd_ext_ha_state_json(root, s, &capture, ""));
    item = cJSON_GetObjectItemCaseSensitive(root, "brightness");
    if (cJSON_IsNumber(item)) {
        value = item->valueint;
    }
    cJSON_Delete(root);
    return value;
}

// Contract: with source none in music mode, a brightness command writes master light.brightness and leaves
// music.brightness alone, and the HA state reports the new master brightness. Defect: music-mode brightness wrote the
// music profile, so HA and the web UI disagreed.
static void test_music_brightness_writes_master(void)
{
    pd_settings_t before = music_record(50, 80);
    pd_settings_t after;

    test_settings_set(&before);
    after = send_command("/light/set", "{\"brightness\":0}");
    CHECK(test_update_ran() && test_update_accepted());
    CHECK(after.light.brightness == 0);
    CHECK(after.light.music.brightness == 80);
    CHECK(after.light.mode == PD_MODE_MUSIC);
    CHECK(ha_brightness(&after) == 0);

    /* A half-scale wire brightness rounds to the master percent. */
    test_settings_set(&before);
    after = send_command("/light/set", "{\"brightness\":128}");
    CHECK(test_update_ran() && test_update_accepted());
    CHECK(after.light.brightness == 50);
    CHECK(after.light.music.brightness == 80);
    CHECK(ha_brightness(&after) == 128);
}

// Contract: with a Bambu source, the mode command music is refused by the light mutator: the store seam runs the
// mutator and the mutator returns false, so the record keeps its printer mode. The same command on a source that
// allows music is accepted, so the refusal comes from the source rule. Defect: the handler accepts a pair that the
// source refuses, or writes the mode around the store.
static void test_mode_refused_keeps_record(void)
{
    pd_settings_t before = printer_record();
    pd_settings_t after;

    test_settings_set(&before);
    after = send_command("/mode/set", "music");
    CHECK(test_update_ran() && !test_update_accepted());
    CHECK(after.light.mode == PD_MODE_PRINTER);

    // Source none with the manual mode allows music, so the mode command is not always refused.
    before = music_record(50, 80);
    before.light.mode = PD_MODE_MANUAL;
    test_settings_set(&before);
    after = send_command("/mode/set", "music");
    CHECK(test_update_ran() && test_update_accepted());
    CHECK(after.light.mode == PD_MODE_MUSIC);
}

// Contract: a color command is refused by the light mutator for a printer source and for a DDP source, and accepted
// for source none: the store seam runs the mutator and the mutator returns false (or true) with the stored record as
// the result. The DDP case holds a valid manual pair, so only the source rule can refuse it. Defect: the handler
// applies a color that a source with no effects refuses.
static void test_color_refused_keeps_record(void)
{
    pd_settings_t before = printer_record();
    pd_settings_t after;

    test_settings_set(&before);
    after = send_command("/light/set", "{\"color\":{\"r\":1,\"g\":2,\"b\":3}}");
    CHECK(test_update_ran() && !test_update_accepted());
    CHECK(after.light.manual.color.r == 0x44 && after.light.manual.color.g == 0x55 &&
          after.light.manual.color.b == 0x66);

    // A DDP source with the manual mode is a valid pair, so the mode rule cannot refuse this color.
    before = music_record(50, 80);
    before.printer.source = PD_SRC_DDP;
    before.light.mode = PD_MODE_MANUAL;
    test_settings_set(&before);
    after = send_command("/light/set", "{\"color\":{\"r\":1,\"g\":2,\"b\":3}}");
    CHECK(test_update_ran() && !test_update_accepted());
    CHECK(after.light.manual.color.r == 0x44 && after.light.manual.color.b == 0x66);

    // Source none with the manual mode accepts a color, so the refusals above come from the source rule.
    before = music_record(50, 80);
    before.light.mode = PD_MODE_MANUAL;
    test_settings_set(&before);
    after = send_command("/light/set", "{\"color\":{\"r\":1,\"g\":2,\"b\":3}}");
    CHECK(test_update_ran() && test_update_accepted());
    CHECK(after.light.manual.color.r == 1 && after.light.manual.color.g == 2 && after.light.manual.color.b == 3);
}

int main(void)
{
    test_music_brightness_writes_master();
    test_mode_refused_keeps_record();
    test_color_refused_keeps_record();
    printf("all light HA tests passed (%d checks)\n", g_checks);
    return 0;
}
