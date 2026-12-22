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
 *
 * Availability contract: the retained printer-availability topic republishes only when the two-value online/offline
 * result changes (and on MQTT connect), not on every printer-link enum change. The suite drives the real printer
 * owner (pd_printer_start with stub transports, test_printer_ticks) through CONNECTING, WAITING, LIVE, and OFFLINE
 * and counts pd_ha_publish calls.
 *
 * Defect that makes the availability case fail: pd_ext_ha_availability() compares the full link enum, so every
 * reconnect attempt republishes "offline" again. The CONNECTING to WAITING step is offline in both states, so it
 * detects the defect: the old code publishes there, the fixed code does not.
 *
 * Empty-object contract: an empty JSON object on the light topic changes nothing. The parser refuses it before
 * the store, so the mutator never runs and no activity is recorded.
 *
 * Defect that makes the empty-object case fail: the light command accepts {} and calls pd_activity(), waking the
 * light from standby. The logo command already refused empty objects, so no existing case covers the light command.
 *
 * Theme-effect contract: the HA main light list exposes the four theme effects and dual heat in enum order, refuses
 * the logo-only effects on the bar, and reports the display names of the menu and logo-only effects. Defect that
 * makes it fail: a missing, misplaced, or misspelled display entry, or a logo-only effect exposed on the main light.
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
// allows music is accepted, so the refusal comes from the source rule. The mode payload matches like every other HA
// payload: case and surrounding whitespace do not matter. Defect: the handler accepts a pair that the source refuses,
// writes the mode around the store, or matches the mode name exactly while the other HA commands do not.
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
    after = send_command("/mode/set", " Music\n");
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

// Contract: the printer-availability topic republishes only when the online/offline result changes, and on force.
// CONNECTING and WAITING are both offline, so moving between them publishes nothing; LIVE publishes "online" once;
// OFFLINE publishes "offline" once; force republishes. Defect: comparing the link enum republishes on every
// reconnect attempt inside offline.
static void test_availability_publishes_only_online_transitions(void)
{
    pd_settings_t ha_source;
    unsigned base;
    static const char live[] =
        "{\"version\":1,\"online\":true,\"phase\":\"printing\",\"error\":false,\"warning\":false}";
    static const char offline[] =
        "{\"version\":1,\"online\":false,\"phase\":\"printing\",\"error\":false,\"warning\":false}";

    memset(&ha_source, 0, sizeof(ha_source));
    ha_source.printer.source = PD_SRC_HA;
    test_settings_set(&ha_source);
    CHECK(pd_printer_start() == ESP_OK);
    pd_printer_apply(PD_CHG_SOURCE);
    test_printer_ticks(1);
    pd_ext_ha_reset();
    base = test_publish_count();

    /* CONNECTING is offline: the first call publishes, the repeat does not. */
    pd_ext_ha_availability(false);
    CHECK(test_publish_count() == base + 1);
    CHECK(strcmp(test_last_publish(), "offline") == 0);
    pd_ext_ha_availability(false);
    CHECK(test_publish_count() == base + 1);

    /* WAITING is still offline: no republish on the enum change. */
    pd_printer_ha_up(true);
    pd_ext_ha_availability(false);
    CHECK(test_publish_count() == base + 1);

    /* LIVE is online: one publish, then silence. */
    CHECK(pd_printer_ha_input(live, sizeof(live) - 1) == ESP_OK);
    pd_ext_ha_availability(false);
    CHECK(test_publish_count() == base + 2);
    CHECK(strcmp(test_last_publish(), "online") == 0);
    pd_ext_ha_availability(false);
    CHECK(test_publish_count() == base + 2);

    /* OFFLINE is offline again: one publish. */
    CHECK(pd_printer_ha_input(offline, sizeof(offline) - 1) == ESP_OK);
    pd_ext_ha_availability(false);
    CHECK(test_publish_count() == base + 3);
    CHECK(strcmp(test_last_publish(), "offline") == 0);
    pd_ext_ha_availability(false);
    CHECK(test_publish_count() == base + 3);

    /* Force republishes even without a change, as MQTT connect needs. */
    pd_ext_ha_availability(true);
    CHECK(test_publish_count() == base + 4);
    CHECK(strcmp(test_last_publish(), "offline") == 0);
}

// Contract: an empty JSON object on the light topic changes nothing: the parser refuses it before the store, so
// the mutator never runs and the stored record is untouched. Defect: the light command accepts {} and records
// user activity, waking the light from standby.
static void test_empty_object_changes_nothing(void)
{
    pd_settings_t before = music_record(50, 80);
    pd_settings_t after;

    test_settings_set(&before);
    CHECK(pd_ext_ha_command("/light/set", "{}", 2));
    CHECK(!test_update_ran());
    pd_settings_get(&after);
    CHECK(memcmp(&before, &after, sizeof(before)) == 0);
}

// Contract: every new main-light effect command is accepted and reported with its HA display name; the three
// logo-only effects are refused on the main light; the main effect list exposes the new effects in enum order and
// omits logo-only effects; the logo state document maps every logo-only effect to its display name. Defect: a new
// enum value without an HA name entry, a swapped name, or a logo-only effect offered on the bar.
static void test_theme_effect_exposure(void)
{
    static const struct {
        pd_fx_t fx;
        const char *display;
    } main_effects[] = {
        {PD_FX_LAGOON, "Lagoon"},
        {PD_FX_SUNSET, "Sunset"},
        {PD_FX_ARCADE, "Arcade"},
        {PD_FX_PRISM, "Prism"},
        {PD_FX_DUAL_HEAT, "Dual heat"},
    };
    static const struct {
        pd_fx_t fx;
        const char *display;
    } logo_effects[] = {
        {PD_FX_MATCH_THEME, "Match theme"},
        {PD_FX_SWEEP, "Sweep"},
        {PD_FX_REVEAL, "Reveal"},
    };
    static const char *const expected_main[] = {
        "Static", "Breathing", "Strobe", "Wave", "Marquee", "Color cycle", "Rainbow",
        "Temperature (Hotend)", "Thermometer (Bed)", "Cylon", "Lagoon", "Sunset", "Arcade",
        "Prism", "Dual heat",
    };
    static const char *const expected_music[] = {
        "Music pulse", "Music level", "Music beat", "Music bloom", "Music rings", "Music flow", "Music spark",
    };
    pd_settings_t base = music_record(50, 80);
    char payload[64];

    base.printer.source = PD_SRC_NONE;
    base.light.mode = PD_MODE_MANUAL;
    base.light.manual.fx = PD_FX_STATIC;
    for (size_t i = 0; i < sizeof(main_effects) / sizeof(main_effects[0]); i++) {
        pd_settings_t after;
        cJSON *root;
        pd_ext_ha_capture_t capture;

        test_settings_set(&base);
        snprintf(payload, sizeof(payload), "{\"effect\":\"%s\"}", main_effects[i].display);
        after = send_command("/light/set", payload);
        CHECK(test_update_ran() && test_update_accepted());
        CHECK(after.light.mode == PD_MODE_MANUAL && after.light.manual.fx == main_effects[i].fx);
        root = cJSON_CreateObject();
        CHECK(root != NULL);
        memset(&capture, 0, sizeof(capture));
        pd_ext_ha_capture(&capture, &after);
        CHECK(pd_ext_ha_state_json(root, &after, &capture, ""));
        CHECK(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(root, "effect")));
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(root, "effect")->valuestring, main_effects[i].display) == 0);
        cJSON_Delete(root);
    }

    for (size_t i = 0; i < sizeof(logo_effects) / sizeof(logo_effects[0]); i++) {
        pd_settings_t before = base;
        pd_settings_t after;

        test_settings_set(&before);
        snprintf(payload, sizeof(payload), "{\"effect\":\"%s\"}", logo_effects[i].display);
        after = send_command("/light/set", payload);
        CHECK(!test_update_ran());
        CHECK(after.light.manual.fx == PD_FX_STATIC);
    }

    {
        pd_settings_t settings = base;
        cJSON *root = cJSON_CreateObject();
        cJSON *list;
        cJSON *item;
        size_t index = 0;

        CHECK(root != NULL);
        test_settings_set(&settings);
        CHECK(pd_ext_ha_components(root, &settings, false));
        list = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "light"), "effect_list");
        CHECK(cJSON_IsArray(list) && cJSON_GetArraySize(list) ==
                                         (int)(sizeof(expected_main) / sizeof(expected_main[0]) +
                                               sizeof(expected_music) / sizeof(expected_music[0])));
        for (size_t i = 0; i < sizeof(expected_main) / sizeof(expected_main[0]); i++, index++) {
            item = cJSON_GetArrayItem(list, (int)index);
            CHECK(cJSON_IsString(item) && strcmp(item->valuestring, expected_main[i]) == 0);
        }
        for (size_t i = 0; i < sizeof(expected_music) / sizeof(expected_music[0]); i++, index++) {
            item = cJSON_GetArrayItem(list, (int)index);
            CHECK(cJSON_IsString(item) && strcmp(item->valuestring, expected_music[i]) == 0);
        }
        cJSON_Delete(root);
    }

    for (size_t i = 0; i < sizeof(logo_effects) / sizeof(logo_effects[0]); i++) {
        pd_settings_t settings;
        char *json;
        cJSON *root;
        cJSON *effect;

        memset(&settings, 0, sizeof(settings));
        settings.light.logo.fx = logo_effects[i].fx;
        test_settings_set(&settings);
        json = pd_ext_ha_logo_state();
        CHECK(json != NULL);
        root = cJSON_Parse(json);
        free(json);
        CHECK(root != NULL);
        effect = cJSON_GetObjectItemCaseSensitive(root, "effect");
        CHECK(cJSON_IsString(effect) && strcmp(effect->valuestring, logo_effects[i].display) == 0);
        cJSON_Delete(root);
    }
}

int main(void)
{
    test_empty_object_changes_nothing();
    test_music_brightness_writes_master();
    test_mode_refused_keeps_record();
    test_color_refused_keeps_record();
    test_availability_publishes_only_online_transitions();
    test_theme_effect_exposure();
    printf("all light HA tests passed (%d checks)\n", g_checks);
    return 0;
}
