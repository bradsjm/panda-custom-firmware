/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_change.c.
 *
 * Contract under test: contract.md sections 6.2, 7.2, and 7.3. Every protocol parses into one breath_change_t, the
 * settings members become one heater patch that the settings codec accepts, and the owner requests keep the fixed
 * order: mode or enable, drying start or stop, filter reset. The enabled default of a mode-only request comes from
 * the applied snapshot.
 *
 * Defect it detects: a protocol that drops a member, accepts an unknown or duplicate member, forces enable on a mode
 * write, loses the current enabled state, applies a settings change after a refused request, or sends requests in a
 * different order. Each defect makes one surface change a value that another surface then contradicts.
 *
 * Why no stronger test covers it: this unit is the only parser of the three protocols and the only builder of the
 * owner request list. The adapters in breath_web.c and breath_ha.c are ESP-IDF glue; the build checks them. The
 * settings codec is linked here so the generated patch is validated by the production validator.
 */
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

#include "breath_change.h"
#include "breath_settings.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _before = g_fail; fn(); printf("%s %s\n", g_fail == _before ? "ok  " : "FAIL", #fn); } while (0)
#define REPORT() do { printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail ? 1 : 0; } while (0)

/** Parses one inline JSON document. */
static cJSON *parse(const char *text)
{
    cJSON *root = cJSON_Parse(text); /* Parsed document. */

    CHECK(root != NULL);
    return root;
}

/** Parses one native command by name. */
static bool native(const char *name, const char *text, breath_change_t *change, bool *known)
{
    cJSON *root = parse(text); /* Command document. */
    char err[96] = "";         /* Parse error. */
    bool ok;                   /* Result. */

    ok = breath_change_native(name, root, change, err, sizeof(err), known);
    cJSON_Delete(root);
    return ok;
}

/** Parses one stock settings root. */
static bool stock_ws(const char *text, breath_change_t *change, bool *refused)
{
    cJSON *root = parse(text); /* Frame. */
    char err[96] = "";         /* Parse error. */
    bool ok;                   /* Result. */

    ok = breath_change_stock_ws(root, change, err, sizeof(err), refused);
    cJSON_Delete(root);
    return ok;
}

/** Parses one Home Assistant command. */
static bool stock_ha(const char *text, breath_change_t *change)
{
    cJSON *root = parse(text); /* Command. */
    char err[96] = "";         /* Parse error. */
    bool ok;                   /* Result. */

    ok = breath_change_stock_ha(root, change, err, sizeof(err));
    cJSON_Delete(root);
    return ok;
}

/* Contract: heater_mode selects a mode and enables, except off, which only disables. Defect: off selects a mode, or
 * auto, on, and dry leave the enabled state to the snapshot. Why no stronger test: this is the only native parser. */
static void test_native_mode(void)
{
    breath_change_t c; /* Parsed change. */
    bool known = false; /* Name flag. */

    CHECK(native("heater_mode", "{\"cmd\":\"heater_mode\",\"mode\":\"auto\"}", &c, &known));
    CHECK(known);
    CHECK(c.have_mode && c.mode == BREATH_MODE_AUTO);
    CHECK(c.have_enable && c.enable);

    CHECK(native("heater_mode", "{\"cmd\":\"heater_mode\",\"mode\":\"on\",\"rearm\":true}", &c, &known));
    CHECK(c.have_mode && c.mode == BREATH_MODE_ON);
    CHECK(c.rearm);

    CHECK(native("heater_mode", "{\"cmd\":\"heater_mode\",\"mode\":\"dry\"}", &c, &known));
    CHECK(c.have_mode && c.mode == BREATH_MODE_DRY);

    memset(&c, 0xA5, sizeof(c));
    CHECK(native("heater_mode", "{\"cmd\":\"heater_mode\",\"mode\":\"off\"}", &c, &known));
    CHECK(!c.have_mode);
    CHECK(c.have_enable && !c.enable);
}

/* Contract: heater_enable, drying_start, drying_stop, and filter_reset set only their own member. Defect: one
 * command sets a second member that its protocol did not ask for. Why no stronger test: one parser, one contract. */
static void test_native_other_commands(void)
{
    breath_change_t c; /* Parsed change. */
    bool known = false; /* Name flag. */

    CHECK(native("heater_enable", "{\"cmd\":\"heater_enable\",\"on\":true}", &c, &known));
    CHECK(c.have_enable && c.enable && !c.have_mode);
    CHECK(native("heater_enable", "{\"cmd\":\"heater_enable\",\"on\":false}", &c, &known));
    CHECK(c.have_enable && !c.enable);

    CHECK(native("drying_start", "{\"cmd\":\"drying_start\"}", &c, &known));
    CHECK(c.have_running && c.running);
    CHECK(native("drying_stop", "{\"cmd\":\"drying_stop\"}", &c, &known));
    CHECK(c.have_running && !c.running);

    CHECK(native("filter_reset", "{\"cmd\":\"filter_reset\"}", &c, &known));
    CHECK(c.filter_reset);
    CHECK(!c.have_running && !c.have_enable && !c.have_mode);
}

/* Contract: an unknown command name is not an error and leaves known false. Defect: the adapter answers 400 for a
 * name that another product owns instead of letting the core answer 404. Why no stronger test: the adapter only
 * forwards known=false. */
static void test_native_unknown_name(void)
{
    breath_change_t c; /* Parsed change. */
    bool known = true; /* Name flag. */

    CHECK(!native("led", "{\"cmd\":\"led\"}", &c, &known));
    CHECK(!known);
    CHECK(!native("printer_disconnect", "{\"cmd\":\"printer_disconnect\"}", &c, &known));
    CHECK(!known);
}

/* Contract: a malformed native command is refused with an error and no member set. Defect: a wrong type, an unknown
 * argument, a duplicate argument, or an unknown mode is accepted. Why no stronger test: the strict key check and the
 * type checks live here. */
static void test_native_rejections(void)
{
    static const struct {
        const char *name;
        const char *text;
    } cases[] = {
        {"heater_mode", "{\"cmd\":\"heater_mode\",\"mode\":\"turbo\"}"},
        {"heater_mode", "{\"cmd\":\"heater_mode\",\"mode\":\"auto\",\"rearm\":1}"},
        {"heater_mode", "{\"cmd\":\"heater_mode\",\"mode\":\"auto\",\"extra\":1}"},
        {"heater_mode", "{\"cmd\":\"heater_mode\",\"mode\":\"auto\",\"mode\":\"on\"}"},
        {"heater_enable", "{\"cmd\":\"heater_enable\",\"on\":1}"},
        {"heater_enable", "{\"cmd\":\"heater_enable\"}"},
        {"drying_start", "{\"cmd\":\"drying_start\",\"on\":true}"},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        cJSON *root = parse(cases[i].text); /* Command. */
        breath_change_t c;                  /* Destination. */
        char err[96] = "";                  /* Reason. */
        bool known = false;                 /* Name flag. */

        CHECK(!breath_change_native(cases[i].name, root, &c, err, sizeof(err), &known));
        CHECK(known);
        CHECK(err[0] != '\0');
        cJSON_Delete(root);
    }
}

/* Contract: every supported stock writable member parses, and read-only members are ignored. Defect: a supported key
 * is dropped, or a read-only key changes a setting. Why no stronger test: this is the only stock /ws parser. */
static void test_stock_ws_members(void)
{
    breath_change_t c; /* Parsed change. */
    bool refused = true; /* Refusal flag. */

    CHECK(stock_ws("{\"settings\":{\"set_temp\":50,\"filtertemp\":35,\"hotbedtemp\":75}}", &c, &refused));
    CHECK(!refused);
    CHECK(c.have_target && c.target_c == 50);
    CHECK(c.have_filter_trig && c.filter_trig_c == 35);
    CHECK(c.have_heat_trig && c.heat_trig_c == 75);

    CHECK(stock_ws("{\"settings\":{\"filament_temp\":55,\"filament_timer\":9,"
                   "\"filament_drying_mode\":3,\"work_mode\":2,\"work_on\":true,\"isrunning\":1}}", &c, &refused));
    CHECK(c.have_custom_c && c.custom_c == 55);
    CHECK(c.have_custom_h && c.custom_h == 9);
    CHECK(c.have_preset && c.preset == BREATH_DRY_CUSTOM);
    CHECK(c.have_mode && c.mode == BREATH_MODE_ON);
    CHECK(c.have_enable && c.enable);
    CHECK(c.have_running && c.running);

    CHECK(stock_ws("{\"settings\":{\"custom_temp\":50,\"custom_timer\":8,\"filament_button\":2,"
                   "\"fw_version\":\"V1.0.4\",\"ptc_heater_status\":0,\"ptc_sensor_status\":0,"
                   "\"warehouse_sensor_status\":0,\"remaining_seconds\":0,\"warehouse_temper\":30}}", &c, &refused));
    CHECK(!breath_change_has_settings(&c));
}

/* Contract: the stock language, printer type, and reset writes are refused and flagged. Defect: one is applied as a
 * setting or answered as a success. Why no stronger test: the flag is the only signal that the adapter answers the
 * unsupported envelope. */
static void test_stock_ws_refused(void)
{
    static const char *const names[] = {"language", "printer_type", "reset", "factory_reset"};

    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char text[96];      /* Frame. */
        breath_change_t c;  /* Destination. */
        bool refused = false; /* Refusal flag. */

        memset(&c, 0xA5, sizeof(c));
        snprintf(text, sizeof(text), "{\"settings\":{\"set_temp\":50,\"%s\":1}}", names[i]);
        CHECK(!stock_ws(text, &c, &refused));
        CHECK(refused);
        CHECK(!c.have_target);
    }
}

/* Contract: a stock frame with an unknown member, a wrong type, or more than one root is refused. Defect: a partial
 * frame applies the members before the bad one. Why no stronger test: this parser validates the whole frame first. */
static void test_stock_ws_rejections(void)
{
    static const char *const cases[] = {
        "{\"settings\":{\"set_temp\":50,\"unknown\":1}}",
        "{\"settings\":{\"set_temp\":50.5}}",
        "{\"settings\":{\"work_mode\":4}}",
        "{\"settings\":{\"isrunning\":2}}",
        "{\"settings\":{\"work_on\":1}}",
        "{\"settings\":{\"set_temp\":50},\"wifi\":{}}",
        "{\"settings\":{\"set_temp\":45,\"set_temp\":\"bad\"}}",
        "{\"settings\":{\"work_on\":true,\"work_on\":false}}",
        "{\"settings\":1}",
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        breath_change_t c;   /* Destination. */
        bool refused = true; /* Refusal flag. */

        memset(&c, 0xA5, sizeof(c));
        CHECK(!stock_ws(cases[i], &c, &refused));
        CHECK(!refused);
        CHECK(!c.have_target);
    }
}

/* Contract: the Home Assistant command keys map to the same change members as the stock keys. Defect: a switch
 * string is read as false, a mode word selects the wrong mode, or a number member is dropped. Why no stronger test:
 * this is the only HA command parser. */
static void test_stock_ha_members(void)
{
    breath_change_t c; /* Parsed change. */

    CHECK(stock_ha("{\"work_on\":\"ON\",\"mode\":\"power on\",\"filament_drying_mode\":\"petg\","
                   "\"target_temp\":45,\"filter_temp\":31,\"heater_temp\":72,\"custom_temp\":44,"
                   "\"custom_timer\":7,\"filter_life_h\":250,\"purge_s\":120}", &c));
    CHECK(c.have_enable && c.enable);
    CHECK(c.have_mode && c.mode == BREATH_MODE_ON);
    CHECK(c.have_preset && c.preset == BREATH_DRY_PETG);
    CHECK(c.have_target && c.target_c == 45);
    CHECK(c.have_filter_trig && c.filter_trig_c == 31);
    CHECK(c.have_heat_trig && c.heat_trig_c == 72);
    CHECK(c.have_custom_c && c.custom_c == 44);
    CHECK(c.have_custom_h && c.custom_h == 7);
    CHECK(c.have_filter_life && c.filter_life_h == 250);
    CHECK(c.have_purge && c.purge_s == 120);

    CHECK(stock_ha("{\"work_on\":false,\"drying_running\":\"OFF\",\"mode\":\"filament drying\","
                   "\"filament_drying_mode\":\"pla\"}", &c));
    CHECK(c.have_enable && !c.enable);
    CHECK(c.have_running && !c.running);
    CHECK(c.have_mode && c.mode == BREATH_MODE_DRY);
    CHECK(c.have_preset && c.preset == BREATH_DRY_PLA);

    CHECK(stock_ha("{\"mode\":\"auto mode\",\"filament_drying_mode\":\"custom\",\"filter_reset\":true}", &c));
    CHECK(c.have_mode && c.mode == BREATH_MODE_AUTO);
    CHECK(c.have_preset && c.preset == BREATH_DRY_CUSTOM);
    CHECK(c.filter_reset);
}

/* Contract: an unknown member, a wrong switch type, an unknown mode, or a non-whole number refuses the whole HA
 * frame. Defect: the adapter applies the valid members of a frame that it should refuse. Why no stronger test:
 * this parser is the only HA input. */
static void test_stock_ha_rejections(void)
{
    static const char *const cases[] = {
        "{\"mode\":\"turbo\"}",
        "{\"work_on\":\"on\"}",
        "{\"drying_running\":2}",
        "{\"filament_drying_mode\":\"abs\"}",
        "{\"target_temp\":45.5}",
        "{\"target_temp\":\"45\"}",
        "{\"filter_reset\":1}",
        "{\"custom_timer\":1,\"custom_timer\":\"bad\",\"work_on\":\"ON\"}",
        "{\"work_on\":\"ON\",\"work_on\":\"OFF\"}",
        "{\"unknown\":1}",
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        breath_change_t c; /* Destination. */

        memset(&c, 0xA5, sizeof(c));
        CHECK(!stock_ha(cases[i], &c));
        CHECK(!c.have_mode && !c.have_enable && !c.have_running && !c.have_target && !c.filter_reset);
    }
}

/*
 * Contract: breath_change_apply_settings writes every present member and only those, and it refuses an out-of-range
 * member without writing any part of the change. Defect: a member that is dropped, a refusal that leaves the earlier
 * members applied, or a range check that accepts a value the settings codec refuses. Why no stronger test: this is
 * the only place that maps a parsed change onto the heater settings record, and the settings codec suites take a
 * JSON document instead.
 */
static void test_settings_apply(void)
{
    breath_change_t c = {0};   /* Change. */
    breath_settings_t settings; /* Destination record. */
    breath_settings_t before;   /* Saved copy. */
    char err[96] = "";          /* Refusal text. */

    breath_settings_defaults(&settings);
    before = settings;
    c.have_target = true;
    c.target_c = 45;
    c.have_custom_h = true;
    c.custom_h = 8;
    CHECK(breath_change_apply_settings(&c, &settings, err, sizeof(err)));
    CHECK(settings.target_c == 45);
    CHECK(settings.dry.custom_h == 8);
    CHECK(settings.filter_trig_c == before.filter_trig_c);
    CHECK(settings.heat_trig_c == before.heat_trig_c);
    CHECK(settings.dry.preset == before.dry.preset);
    CHECK(settings.dry.custom_c == before.dry.custom_c);
    CHECK(settings.purge_s == before.purge_s);
    CHECK(settings.filter_life_h == before.filter_life_h);

    /* An out-of-range target refuses the whole change. */
    settings = before;
    c = (breath_change_t){0};
    c.have_target = true;
    c.target_c = BREATH_TARGET_MAX_C + 1;
    err[0] = '\0';
    CHECK(!breath_change_apply_settings(&c, &settings, err, sizeof(err)));
    CHECK(err[0] != '\0');
    CHECK(memcmp(&settings, &before, sizeof(settings)) == 0);

    /* A valid member earlier in the change is not written when a later member is refused. */
    c = (breath_change_t){0};
    c.have_purge = true;
    c.purge_s = 120;
    c.have_filter_life = true;
    c.filter_life_h = BREATH_FILTER_LIFE_MAX_H + 1;
    CHECK(!breath_change_apply_settings(&c, &settings, NULL, 0));
    CHECK(memcmp(&settings, &before, sizeof(settings)) == 0);
}

/* Contract: a mode-only stock frame keeps the snapshot enabled state, and an explicit work_on wins. Defect: the
 * adapter forces enable or drops it. Why no stronger test: the request builder is the only consumer of the snapshot
 * default. */
static void test_requests_enabled_default(void)
{
    breath_snapshot_t snapshot = {0}; /* Current state. */
    breath_request_t requests[3];     /* Built requests. */
    size_t count = 0;                 /* Requests built. */
    char err[96] = "";                /* Refusal. */
    breath_change_t c;                /* Change. */
    bool refused = false;             /* Refusal flag. */

    snapshot.enabled = false;
    CHECK(stock_ws("{\"settings\":{\"work_mode\":2}}", &c, &refused));
    CHECK(breath_change_requests(&c, &snapshot, requests, &count, err, sizeof(err)));
    CHECK(count == 1);
    CHECK(requests[0].cmd == BREATH_CMD_MODE);
    CHECK(requests[0].mode == BREATH_MODE_ON);
    CHECK(requests[0].enable == false);

    CHECK(stock_ws("{\"settings\":{\"work_mode\":3,\"work_on\":true}}", &c, &refused));
    CHECK(breath_change_requests(&c, &snapshot, requests, &count, err, sizeof(err)));
    CHECK(count == 1);
    CHECK(requests[0].cmd == BREATH_CMD_MODE);
    CHECK(requests[0].enable == true);
}

/* Contract: native off is one enable request, a filter reset alone is one filter reset request, and a Home Assistant
 * target with a filter reset builds nothing. Defect: off selects a mode, or a combined change applies the target and
 * then refuses the filter reset, which leaves half the change applied. Why no stronger test: this builder is the only
 * producer of the owner request list. */
static void test_requests_native_and_ha(void)
{
    breath_snapshot_t snapshot = {0}; /* Current state. */
    breath_request_t requests[3];     /* Built requests. */
    size_t count = 0;                 /* Requests built. */
    char err[96] = "";                /* Refusal. */
    breath_change_t c;                /* Change. */
    bool known = false;               /* Name flag. */

    snapshot.enabled = true;
    CHECK(native("heater_mode", "{\"cmd\":\"heater_mode\",\"mode\":\"off\"}", &c, &known));
    CHECK(breath_change_requests(&c, &snapshot, requests, &count, err, sizeof(err)));
    CHECK(count == 1);
    CHECK(requests[0].cmd == BREATH_CMD_ENABLE);
    CHECK(requests[0].enable == false);

    CHECK(native("filter_reset", "{\"cmd\":\"filter_reset\"}", &c, &known));
    CHECK(breath_change_requests(&c, &snapshot, requests, &count, err, sizeof(err)));
    CHECK(count == 1);
    CHECK(requests[0].cmd == BREATH_CMD_FILTER_RESET);

    CHECK(stock_ha("{\"target_temp\":45,\"filter_reset\":true}", &c));
    CHECK(breath_change_has_settings(&c));
    CHECK(!breath_change_requests(&c, &snapshot, requests, &count, err, sizeof(err)));
    CHECK(count == 0);
}

/* Contract: the mode and drying requests keep that order, a filter reset added to either is refused before any
 * request, and a work_on false with a drying start is refused before any request. Defect: a reordered list starts
 * drying before the mode, or a combined filter reset applies the runtime actions first. Why no stronger test: this
 * builder is the only order source. */
static void test_requests_order_and_conflict(void)
{
    breath_snapshot_t snapshot = {0}; /* Current state. */
    breath_request_t requests[3];     /* Built requests. */
    size_t count = 99;                /* Requests built. */
    char err[96] = "";                /* Refusal. */
    breath_change_t c = {0};          /* Change. */

    snapshot.enabled = true;
    c.have_mode = true;
    c.mode = BREATH_MODE_DRY;
    c.have_enable = true;
    c.enable = true;
    c.have_running = true;
    c.running = true;
    CHECK(breath_change_requests(&c, &snapshot, requests, &count, err, sizeof(err)));
    CHECK(count == 2);
    CHECK(requests[0].cmd == BREATH_CMD_MODE);
    CHECK(requests[1].cmd == BREATH_CMD_DRYING_START);

    c.filter_reset = true;
    CHECK(!breath_change_requests(&c, &snapshot, requests, &count, err, sizeof(err)));
    CHECK(count == 0);
    c.filter_reset = false;

    c.enable = false;
    CHECK(!breath_change_requests(&c, &snapshot, requests, &count, err, sizeof(err)));
    CHECK(count == 0);
    CHECK(err[0] != '\0');
}

int main(void)
{
    RUN(test_native_mode);
    RUN(test_native_other_commands);
    RUN(test_native_unknown_name);
    RUN(test_native_rejections);
    RUN(test_stock_ws_members);
    RUN(test_stock_ws_refused);
    RUN(test_stock_ws_rejections);
    RUN(test_stock_ha_members);
    RUN(test_stock_ha_rejections);
    RUN(test_settings_apply);
    RUN(test_requests_enabled_default);
    RUN(test_requests_native_and_ha);
    RUN(test_requests_order_and_conflict);
    REPORT();
}
