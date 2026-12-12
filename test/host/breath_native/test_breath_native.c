/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests of the Breath native state, fault, and history serializers (findings U-1, U-2, U-3, U-4).
 *
 * Contract: UI contract 2.0 (the heater and printer state members), 4.2 (one history page: degrees, null for an
 * invalid second, next is the last included sequence), 7.4 (boot_id plus the faults list, with one FaultEntry per
 * recorded fault), system contract 5 (the printer view copies the shared snapshot, and Auto needs a live print with
 * confirmed material and a bed measurement under 60 seconds old), 7 and 8, and ui/src/api/types.ts (HeaterSnap,
 * HeaterPrinter, HeaterHistory, FaultEntry).
 * Defect: before this fix the extension state hook added nothing, so GET /api/state had no
 * heater or printer member and the UI resolved the device as unsupported (U-1). The fault route reported a
 * fault-free boot as a load failure instead of a valid empty list (U-2). The history route sent deci-degrees with the
 * -32768 sentinel (U-3) and next one past the last included point (U-4). The printer adapter dropped the shared tray,
 * material, chamber, and field records, so Auto could not see a confirmed material and never heated. Other reports
 * could also keep a stale hot bed eligible indefinitely, or relay lag could count twice.
 * Why no stronger test exists: this suite compiles the real products/breath/main/breath_ext.c, the real printer
 * adapter, the real policy, and the real pure serializers with the ESP-IDF stubs of test/host/heater_settings, so
 * it drives the production functions from the shared snapshot type through the policy decision. No device runs
 * here, so the HTTP layer and the WebSocket push are not exercised; the route handlers only order the same calls.
 */
#include <stdio.h>
#include <string.h>

#include "cJSON.h"

#include "pd.h"
#include "pd_ext.h"

#include "breath_control.h"
#include "breath_history.h"
#include "breath_native_json.h"
#include "breath_policy.h"
#include "breath_printer.h"
#include "breath_settings.h"
#include "breath_types.h"

/* Number of checks and failures so far. */
static int g_checks, g_failed;

#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* Known applied snapshot returned by the stubbed owner. */
static breath_snapshot_t g_snap;
/* Known printer snapshot returned by the stubbed printer module. */
static pd_printer_snapshot_t g_printer;
/* Known sharing status returned by the stubbed relay module. */
static pd_relay_status_t g_relay;
/* Known fault list returned by the stubbed owner. */
static breath_faults_record_t g_faults;
/* True when the stubbed owner has a fault list. */
static bool g_have_faults;

/* Stub of the owner snapshot copy: returns the known applied snapshot. */
void breath_control_snapshot(breath_snapshot_t *out) { *out = g_snap; }
/* Stub of the coherent capture: returns the known snapshot, printer, and relay fixtures. */
void breath_control_capture(breath_snapshot_t *snapshot, pd_printer_snapshot_t *printer, pd_relay_status_t *relay)
{
    *snapshot = g_snap;
    *printer = g_printer;
    *relay = g_relay;
}
/* Stub of the owner start. */
esp_err_t breath_control_start(void) { return ESP_OK; }
/* Stub of one history page. */
uint32_t breath_control_history_page(uint32_t after, uint32_t limit, breath_history_page_t *page)
{
    (void)after; (void)limit; (void)page; return 0;
}
/* Stub of the fault list copy: returns the known list when set. */
bool breath_control_faults(breath_faults_record_t *out) { if (g_have_faults) *out = g_faults; return g_have_faults; }
/* Stub of one owner request. */
breath_result_t breath_control_request(const breath_request_t *request)
{
    (void)request; return breath_result_make(BREATH_STATUS_OK, BREATH_REASON_NONE);
}
/* Stub of the OTA admission change. */
void breath_control_ota(bool active) { (void)active; }
/* Stub of the owner running flag. */
bool breath_control_ready(void) { return true; }
/* Stub of the result text. */
const char *breath_result_text(breath_result_t result) { (void)result; return ""; }
/* Stub of the printer start. */
esp_err_t pd_printer_start(void) { return ESP_OK; }
/* Stub of the printer apply. */
void pd_printer_apply(uint32_t mask) { (void)mask; }
/* Stub of the full-report throttle: a nonzero wait the document must copy. */
uint32_t pd_printer_full_wait_s(void) { return 123; }

/* Fills the known heater snapshot: On, heating, a valid target, one job, filter usage, and a latched fault. */
/** Network status for the state hook: the heater members do not read it, so a zeroed status serves every case. */
static const pd_net_status_t k_net;

static void fill_snapshot(void)
{
    memset(&g_snap, 0, sizeof(g_snap));
    g_snap.mode = BREATH_MODE_ON;
    g_snap.selected = BREATH_MODE_ON;
    g_snap.enabled = true;
    g_snap.op = BREATH_OP_HEATING;
    g_snap.reason = BREATH_REASON_RISING;
    g_snap.have_inhibit = false;
    g_snap.target.valid = true;
    g_snap.target.eff_c = 45;
    g_snap.target.src = BREATH_TARGET_SHARED;
    g_snap.target.class_valid = false;
    g_snap.chamber.valid = true;
    g_snap.chamber.calibrated_valid = true;
    g_snap.chamber.c = 41.5;
    g_snap.chamber.raw_valid = true;
    g_snap.chamber.raw_c = 42.0;
    g_snap.chamber.age_ms = 250;
    g_snap.chamber.fault = BREATH_NTC_FAULT_NONE;
    g_snap.element.valid = true;
    g_snap.element.calibrated_valid = true;
    g_snap.element.c = 71.9;
    g_snap.element.raw_valid = true;
    g_snap.element.raw_c = 72.3;
    g_snap.element.age_ms = 250;
    g_snap.element.fault = BREATH_NTC_FAULT_NONE;
    g_snap.heater_on = true;
    g_snap.blower_on = true;
    g_snap.dry.target_c = 60;
    g_snap.dry.running = false;
    g_snap.have_cool = true;
    g_snap.cool_left_s = 42;
    memcpy(g_snap.material.name, "PETG", 5);
    g_snap.material.cls = BREATH_CLASS_PETG;
    g_snap.material.heat = true;
    g_snap.material.cls_target_c = 45;
    g_snap.material.job_count = 2;
    g_snap.material.job[0] = BREATH_CLASS_PLA;
    g_snap.material.job[1] = BREATH_CLASS_PETG;
    g_snap.material.meta = BREATH_META_OK;
    g_snap.filter.used_valid = true;
    g_snap.filter.used_h = 12.5f;
    g_snap.filter.left_valid = true;
    g_snap.filter.left_h = 487.5f;
    g_snap.filter.persist_ok = true;
    g_snap.fault.latched = true;
    g_snap.fault.code = BREATH_FAULT_SENSOR_OPEN;
    g_snap.fault.have_seq = true;
    g_snap.fault.seq = 42;
    g_snap.leds[0] = BREATH_LED_ON;
    g_snap.leds[1] = BREATH_LED_OFF;
    g_snap.leds[2] = BREATH_LED_BLINK1;
    g_snap.leds[3] = BREATH_LED_OFF;
    g_snap.relay_rev_valid = true;
    g_snap.relay_rev = 4;
    g_snap.boot_id = 17;
    g_snap.seq = 1234;
    g_snap.point.s = 1234;
    g_snap.point.c = 415;
    g_snap.point.e = 719;
    g_snap.point.t = 450;
    g_snap.point.f = 3;
}

/* Fills the known printer snapshot and sharing status. */
static void fill_printer(void)
{
    memset(&g_printer, 0, sizeof(g_printer));
    g_printer.source = PD_SRC_BAMBU;
    g_printer.link = PD_LINK_LIVE;
    g_printer.phase = PD_PHASE_PRINTING;
    g_printer.progress = 42;
    g_printer.fan = 40;
    g_printer.remaining_min = 63;
    g_printer.layer = 120;
    g_printer.total_layers = 300;
    g_printer.nozzle = 230.1f;
    g_printer.nozzle_target = 230.0f;
    g_printer.bed = 60.5f;
    g_printer.bed_target = 60.0f;
    g_printer.stage = 0;
    g_printer.error = false;
    g_printer.warning = false;
    g_printer.tray_kind = PD_TRAY_AMS;
    g_printer.tray_ams = 0;
    g_printer.tray_slot = 2;
    memcpy(g_printer.material, "PETG", 5);
    g_printer.chamber_valid = true;
    g_printer.chamber_c = 38.5f;
    g_printer.last_report_us = 98000000;
    g_printer.phase_field.state = PD_FIELD_FRESH;
    g_printer.phase_field.age_s = 2;
    g_printer.bed_field.state = PD_FIELD_FRESH;
    g_printer.bed_field.age_s = 2;
    g_printer.tray_field.state = PD_FIELD_FRESH;
    g_printer.tray_field.age_s = 2;
    g_printer.material_field.state = PD_FIELD_UNCONFIRMED;
    g_printer.material_field.age_s = 2;
    memset(&g_relay, 0, sizeof(g_relay));
    g_relay.role = PD_RELAY_FOLLOW;
    memcpy(g_relay.peer_ip, "192.168.1.50", 13);
    g_relay.peer_rssi = -54;
    g_relay.self_rssi = -55;
    g_relay.rev_valid = true;
    g_relay.rev = 4;
}

/* Returns true when obj has exactly the n named members, each once. */
static int has_keys(cJSON *obj, const char *const *keys, size_t n)
{
    size_t count = 0, i;
    cJSON *item;

    for (item = obj != NULL ? obj->child : NULL; item != NULL; item = item->next) count++;
    if (count != n) return 0;
    for (i = 0; i < n; i++) if (cJSON_GetObjectItemCaseSensitive(obj, keys[i]) == NULL) return 0;
    return 1;
}

/* U-1: GET /api/state heater member carries every HeaterSnap field of ui/src/api/types.ts. */
static void test_heater_state_field_set(void)
{
    static const char *const k_heater[] = {
        "mode", "selected", "enabled", "op", "reason", "inhibit", "target", "chamber", "element", "heater_on",
        "blower_on", "dry", "purge_left_s", "cool_left_s", "material", "filter", "fault",
        "leds", "boot_id", "seq", "point",
    };
    static const char *const k_target[] = {"eff_c", "src", "shared_c", "class_c"};
    static const char *const k_sensor[] = {"c", "raw_c", "valid", "age_ms", "fault"};
    static const char *const k_dry[] = {"preset", "target_c", "hours", "running", "left_s", "total_s"};
    static const char *const k_material[] = {"name", "cls", "heat", "cls_target_c", "job", "job_lock", "meta"};
    static const char *const k_filter[] = {"used_h", "left_h", "life_h", "due", "persist_ok"};
    static const char *const k_fault[] = {"code", "seq"};
    static const char *const k_leds[] = {"auto", "on", "dry", "power"};
    pd_ext_state_capture_t capture; /* Snapshot capture. */
    cJSON *root;                    /* State document. */
    cJSON *heater;                  /* Heater member. */
    cJSON *point;                   /* Graph point. */

    fill_snapshot();
    memset(&capture, 0, sizeof(capture));
    pd_ext_state_capture(&capture);
    root = cJSON_CreateObject();
    CHECK(root != NULL);
    pd_settings_t settings = {0};
    settings.heater.target_c = 45;
    settings.heater.dry.preset = BREATH_DRY_PETG;
    settings.heater.dry.custom_h = 12;
    settings.heater.filter_life_h = 500;
    CHECK(pd_ext_state_json(root, &settings, &k_net, &capture, 100000000));
    heater = cJSON_GetObjectItemCaseSensitive(root, "heater");
    CHECK(has_keys(heater, k_heater, sizeof(k_heater) / sizeof(k_heater[0])));
    CHECK(cJSON_GetObjectItemCaseSensitive(heater, "mode")->valuestring != NULL &&
          strcmp(cJSON_GetObjectItemCaseSensitive(heater, "mode")->valuestring, "on") == 0);
    CHECK(has_keys(cJSON_GetObjectItemCaseSensitive(heater, "target"), k_target, 4));
    CHECK(has_keys(cJSON_GetObjectItemCaseSensitive(heater, "chamber"), k_sensor, 5));
    CHECK(has_keys(cJSON_GetObjectItemCaseSensitive(heater, "element"), k_sensor, 5));
    CHECK(has_keys(cJSON_GetObjectItemCaseSensitive(heater, "dry"), k_dry, 6));
    CHECK(has_keys(cJSON_GetObjectItemCaseSensitive(heater, "material"), k_material, 7));
    CHECK(has_keys(cJSON_GetObjectItemCaseSensitive(heater, "filter"), k_filter, 5));
    CHECK(has_keys(cJSON_GetObjectItemCaseSensitive(heater, "fault"), k_fault, 2));
    CHECK(has_keys(cJSON_GetObjectItemCaseSensitive(heater, "leds"), k_leds, 4));
    CHECK(cJSON_GetObjectItemCaseSensitive(heater, "inhibit")->type == cJSON_NULL);
    CHECK(cJSON_GetObjectItemCaseSensitive(heater, "dry")->child != NULL);
    CHECK(cJSON_GetObjectItemCaseSensitive(heater, "material")->child != NULL);
    point = cJSON_GetObjectItemCaseSensitive(heater, "point");
    CHECK(point != NULL && point->type == cJSON_Object);
    CHECK(cJSON_GetObjectItemCaseSensitive(point, "c")->valuedouble == 41.5);
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(heater, "op")->valuestring, "heating") == 0);
    cJSON_Delete(root);
}

/* U-1: GET /api/state printer member carries every HeaterPrinter field, from the snapshot and settings. */
static void test_printer_state_field_set(void)
{
    static const char *const k_printer[] = {
        "source", "link", "phase", "progress", "remaining_min", "layer", "total_layers", "nozzle",
        "nozzle_target", "bed", "bed_target", "fan", "stage", "stage_text", "error", "warning", "print_error",
        "job", "age_s", "full_wait_s", "name", "model", "serial", "ip", "relay", "relay_ip", "relay_rssi",
        "rssi_smooth", "tray", "material", "chamber", "relay_rev", "fields",
    };
    static const char *const k_tray[] = {"kind", "ams", "slot"};
    static const char *const k_fields[] = {"phase", "bed", "tray", "material"};
    static const char *const k_field[] = {"state", "age_s"};
    pd_ext_state_capture_t capture; /* Snapshot capture. */
    pd_settings_t settings;         /* Bound printer settings. */
    cJSON *root;                    /* State document. */
    cJSON *printer;                 /* Printer member. */

    fill_snapshot();
    fill_printer();
    memset(&settings, 0, sizeof(settings));
    settings.printer.source = PD_SRC_BAMBU;
    snprintf(settings.printer.pr_name, sizeof(settings.printer.pr_name), "Workshop P1S");
    snprintf(settings.printer.pr_model, sizeof(settings.printer.pr_model), "C12");
    snprintf(settings.printer.pr_serial, sizeof(settings.printer.pr_serial), "01P00A000000001");
    snprintf(settings.printer.pr_ip, sizeof(settings.printer.pr_ip), "192.168.1.42");
    memset(&capture, 0, sizeof(capture));
    pd_ext_state_capture(&capture);
    /* The document reads the printer snapshot of the same capture, not a second printer read. */
    snprintf(capture.printer.job, sizeof(capture.printer.job), "%s", "capture-job");
    root = cJSON_CreateObject();
    CHECK(root != NULL);
    CHECK(pd_ext_state_json(root, &settings, &k_net, &capture, 100000000));
    printer = cJSON_GetObjectItemCaseSensitive(root, "printer");
    CHECK(printer != NULL);
    CHECK(cJSON_GetObjectItemCaseSensitive(printer, "job") != NULL);
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(printer, "job")->valuestring, "capture-job") == 0);
    CHECK(has_keys(printer, k_printer, sizeof(k_printer) / sizeof(k_printer[0])));
    CHECK(has_keys(cJSON_GetObjectItemCaseSensitive(printer, "tray"), k_tray, 3));
    CHECK(has_keys(cJSON_GetObjectItemCaseSensitive(printer, "fields"), k_fields, 4));
    CHECK(has_keys(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(printer, "fields"), "phase"),
                   k_field, 2));
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(printer, "link")->valuestring, "live") == 0);
    CHECK(cJSON_GetObjectItemCaseSensitive(printer, "age_s")->valuedouble == 2);
    CHECK(cJSON_GetObjectItemCaseSensitive(printer, "full_wait_s")->valuedouble == 123); /* Throttle of the stub. */
    CHECK(cJSON_GetObjectItemCaseSensitive(printer, "relay_rev")->valuedouble == 4);
    CHECK(cJSON_GetObjectItemCaseSensitive(printer, "relay_rssi")->valuedouble == -54);
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(printer, "name")->valuestring, "Workshop P1S") == 0);
    cJSON_Delete(root);
    /* An unknown stage is null, never -1: the shared serializer reports the same shape as the light document. */
    g_printer.stage = -1;
    memset(&capture, 0, sizeof(capture));
    pd_ext_state_capture(&capture);
    root = cJSON_CreateObject();
    CHECK(root != NULL);
    CHECK(pd_ext_state_json(root, &settings, &k_net, &capture, 100000000));
    printer = cJSON_GetObjectItemCaseSensitive(root, "printer");
    CHECK(printer != NULL);
    CHECK(has_keys(printer, k_printer, sizeof(k_printer) / sizeof(k_printer[0])));
    CHECK(cJSON_GetObjectItemCaseSensitive(printer, "stage")->type == cJSON_NULL);
    cJSON_Delete(root);
}

/* U-2: the fault document is boot_id plus the faults list. One recorded fault keeps the UI schema and the FaultEntry
 * members, and a fault-free boot is a valid document with an empty list. Defect: a dropped or renamed entry field, a
 * channel sent as the raw deci sentinel, or an empty record reported as a load failure. Why no stronger test: the
 * serializer is the production function; the web handler calls it with the owner copy. */
static void test_faults_list(void)
{
    static const char *const k_root[] = {"boot_id", "faults"};
    static const char *const k_entry[] = {
        "seq", "code", "boot", "up_s", "mode", "target_c", "ch_c", "el_c", "ch_ok", "el_ok", "heat", "air",
    };
    breath_faults_record_t record; /* RAM history. */
    pd_ext_state_capture_t capture; /* Snapshot capture. */
    cJSON *root;                    /* Document. */
    cJSON *faults;                  /* Fault array. */
    cJSON *entry;                   /* First fault. */
    bool serialized;                /* Serializer result. */

    fill_snapshot();
    memset(&capture, 0, sizeof(capture));
    pd_ext_state_capture(&capture);

    memset(&record, 0, sizeof(record));
    record.count = 1;
    record.entries[0].seq = 42;
    record.entries[0].code = BREATH_FAULT_SENSOR_OPEN;
    record.entries[0].boot_id = 16;
    record.entries[0].uptime_s = 5421;
    record.entries[0].mode = BREATH_MODE_AUTO;
    record.entries[0].target_c = 45;
    record.entries[0].chamber_dc = 381;
    record.entries[0].chamber_ok = true;
    record.entries[0].element_dc = BREATH_DECI_INVALID;
    record.entries[0].element_ok = false;
    record.entries[0].heater_on = false;
    record.entries[0].blower_on = true;
    root = cJSON_CreateObject();
    CHECK(root != NULL);
    serialized = breath_native_faults_json(root, &record, &capture.snapshot);
    CHECK(serialized);
    if (serialized) {
        CHECK(has_keys(root, k_root, 2));
        CHECK(cJSON_GetObjectItemCaseSensitive(root, "boot_id")->valuedouble == 17);
        faults = cJSON_GetObjectItemCaseSensitive(root, "faults");
        CHECK(cJSON_GetArraySize(faults) == 1);
        entry = cJSON_GetArrayItem(faults, 0);
        CHECK(has_keys(entry, k_entry, sizeof(k_entry) / sizeof(k_entry[0])));
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(entry, "code")->valuestring, "sensor_open") == 0);
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(entry, "mode")->valuestring, "auto") == 0);
        CHECK(cJSON_GetObjectItemCaseSensitive(entry, "ch_c")->valuedouble == 38.1);
        CHECK(cJSON_GetObjectItemCaseSensitive(entry, "el_c")->type == cJSON_NULL);
    }
    cJSON_Delete(root);

    /* A fault-free boot is a valid document with an empty list. */
    memset(&record, 0, sizeof(record));
    root = cJSON_CreateObject();
    CHECK(root != NULL);
    serialized = breath_native_faults_json(root, &record, &capture.snapshot);
    CHECK(serialized);
    if (serialized) {
        CHECK(has_keys(root, k_root, 2));
        CHECK(cJSON_GetObjectItemCaseSensitive(root, "boot_id")->valuedouble == 17);
        faults = cJSON_GetObjectItemCaseSensitive(root, "faults");
        CHECK(cJSON_IsArray(faults));
        CHECK(cJSON_GetArraySize(faults) == 0);
    }
    cJSON_Delete(root);
}

/* U-3 and U-4: the serializer writes each point in degrees or null, and next is the page cursor it was given. Defect:
 * a point sent as deci-degrees, the -32768 sentinel sent as a number, or a next cursor that is not the last included
 * sequence. Why no stronger test: breath_history owns the ring traversal and page faces (test_gaps_and_cursor and
 * test_capacity_and_lost), and this test gives the serializer a fixed page. */
static void test_history_wire_values(void)
{
    breath_history_page_t page; /* Fixed page. */
    cJSON *root;                /* Document. */
    cJSON *points;              /* Point array. */
    cJSON *p0;                  /* First point. */
    cJSON *p1;                  /* Second point. */
    bool serialized;            /* Serializer result. */

    memset(&page, 0, sizeof(page));
    page.boot_id = 17u;
    page.next = 101u;
    page.lost = true;
    page.count = 2u;
    page.points[0].s = 100u;
    page.points[0].c = 415;
    page.points[0].e = BREATH_DECI_INVALID;
    page.points[0].t = 450;
    page.points[0].f = 1u;
    page.points[1].s = 101u;
    page.points[1].c = 0;
    page.points[1].e = 720;
    page.points[1].t = 550;
    page.points[1].f = 3u;

    root = cJSON_CreateObject();
    CHECK(root != NULL);
    serialized = breath_native_history_json(root, &page);
    CHECK(serialized);
    if (serialized) {
        CHECK(cJSON_GetObjectItemCaseSensitive(root, "boot_id")->valuedouble == 17);
        CHECK(cJSON_GetObjectItemCaseSensitive(root, "interval_s")->valuedouble == 1);
        CHECK(cJSON_GetObjectItemCaseSensitive(root, "next")->valuedouble == 101);
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "lost")));
        points = cJSON_GetObjectItemCaseSensitive(root, "points");
        CHECK(cJSON_IsArray(points) && cJSON_GetArraySize(points) == 2);
        p0 = cJSON_GetArrayItem(points, 0);
        CHECK(cJSON_GetObjectItemCaseSensitive(p0, "s")->valuedouble == 100);
        CHECK(cJSON_GetObjectItemCaseSensitive(p0, "c")->valuedouble == 41.5);
        CHECK(cJSON_GetObjectItemCaseSensitive(p0, "e")->type == cJSON_NULL);
        CHECK(cJSON_GetObjectItemCaseSensitive(p0, "t")->valuedouble == 45);
        CHECK(cJSON_GetObjectItemCaseSensitive(p0, "f")->valuedouble == 1);
        p1 = cJSON_GetArrayItem(points, 1);
        CHECK(cJSON_GetObjectItemCaseSensitive(p1, "s")->valuedouble == 101);
        CHECK(cJSON_GetObjectItemCaseSensitive(p1, "c")->valuedouble == 0);
        CHECK(cJSON_GetObjectItemCaseSensitive(p1, "e")->valuedouble == 72);
        CHECK(cJSON_GetObjectItemCaseSensitive(p1, "t")->valuedouble == 55);
        CHECK(cJSON_GetObjectItemCaseSensitive(p1, "f")->valuedouble == 3);
    }
    cJSON_Delete(root);
}

/* Fills the shared printer snapshot of a live ABS print with bed 80 °C and the chosen material field state. */
static void fill_auto_printer(const char *material, pd_field_state_t material_state)
{
    memset(&g_printer, 0, sizeof(g_printer));
    g_printer.source = PD_SRC_BAMBU;
    g_printer.link = PD_LINK_LIVE;
    g_printer.phase = PD_PHASE_PRINTING;
    g_printer.bed = 80.0f;
    g_printer.bed_target = 80.0f;
    g_printer.nozzle = 230.0f;
    g_printer.nozzle_target = 230.0f;
    g_printer.job_gen = 9;
    snprintf(g_printer.job, sizeof(g_printer.job), "bracket.3mf");
    g_printer.last_report_us = 99000000;
    g_printer.bed_received_us = 98000000;
    g_printer.tray_kind = PD_TRAY_AMS;
    g_printer.tray_ams = 0;
    g_printer.tray_slot = 2;
    snprintf(g_printer.material, sizeof(g_printer.material), "%s", material);
    g_printer.chamber_valid = true;
    g_printer.chamber_c = 50.0f;
    g_printer.phase_field.state = PD_FIELD_FRESH;
    g_printer.phase_field.age_s = 2;
    g_printer.bed_field.state = PD_FIELD_FRESH;
    g_printer.bed_field.age_s = 2;
    g_printer.tray_field.state = PD_FIELD_FRESH;
    g_printer.tray_field.age_s = 2;
    g_printer.material_field.state = material_state;
    g_printer.material_field.age_s = 2;
}

/* Runs the real adapter and the real Auto policy on the shared snapshot and reports whether heat is eligible. */
static bool auto_heat_eligible(int64_t now_us)
{
    breath_printer_view_t view;       /* Adapter output. */
    breath_settings_t settings;       /* Heater settings. */
    breath_policy_state_t state;      /* Policy state. */
    breath_policy_out_t out;          /* Policy decision. */
    breath_sensor_view_t chamber;     /* Chamber input. */

    breath_printer_view_update(&view, &g_printer, &g_relay, now_us);
    breath_settings_defaults(&settings);
    settings.target_c = 45;
    memset(&chamber, 0, sizeof(chamber));
    chamber.valid = true;
    chamber.calibrated_valid = true;
    chamber.c = 25.0;
    chamber.raw_valid = true;
    chamber.raw_c = 25.0;
    breath_policy_init(&state, &out);
    breath_policy_step(&settings, &view, &chamber, BREATH_MODE_AUTO, true, (uint64_t)now_us, &state, &out);
    return out.demand == BREATH_DEMAND_HEAT;
}

/* Contract: the production adapter copies the shared tray, material, chamber, and field records, and the real Auto
 * policy heats only for a live print with confirmed, heat-capable material. Defect: an adapter that drops the
 * material or the field states so Auto never heats, that synthesizes a fresh field, that admits a rev-3 relay or
 * an unconfirmed material, or that accepts a report exactly 60 s old. Why no stronger test: this drives the real
 * adapter function directly from the shared snapshot type; a device run would add transport, not adapter logic. */
static void test_auto_adapter_direct_rev4_rev3(void)
{
    breath_printer_view_t view; /* Adapter output. */
    const int64_t now = 100000000; /* Report clock: 1 s after the last report. */

    /* Direct: the snapshot values reach the view, and the material is confirmed. */
    fill_auto_printer("ABS", PD_FIELD_FRESH);
    memset(&g_relay, 0, sizeof(g_relay));
    g_relay.role = PD_RELAY_DIRECT;
    breath_printer_view_update(&view, &g_printer, &g_relay, now);
    CHECK(view.live);
    CHECK(view.bound);
    CHECK(view.tray_kind == BREATH_TRAY_AMS);
    CHECK(view.tray_ams == 0 && view.tray_slot == 2);
    CHECK(strcmp(view.material, "ABS") == 0);
    CHECK(view.chamber_valid && view.chamber_c == 50.0f);
    CHECK(view.phase.state == BREATH_FIELD_FRESH && view.phase.age_s == 2);
    CHECK(view.bed.state == BREATH_FIELD_FRESH && view.bed.age_s == 2);
    CHECK(view.material_field.state == BREATH_FIELD_FRESH);
    CHECK(view.meta == BREATH_META_OK);
    CHECK(auto_heat_eligible(now));

    /* Non-bed reports keep the link live but do not renew a retained measurement. */
    g_printer.bed_field = (pd_printer_field_t){.state = PD_FIELD_MISSING};
    g_printer.last_report_us = 157000000;
    CHECK(auto_heat_eligible(157999999));
    CHECK(!auto_heat_eligible(158000000));
    g_printer.bed_received_us = 0;
    CHECK(!auto_heat_eligible(157999999));

    /* A rev-4 follower supplies the same confirmed material. */
    fill_auto_printer("ABS", PD_FIELD_FRESH);
    g_relay.role = PD_RELAY_FOLLOW;
    g_relay.rev_valid = true;
    g_relay.rev = 4;
    snprintf(g_relay.peer_ip, sizeof(g_relay.peer_ip), "192.168.1.50");
    breath_printer_view_update(&view, &g_printer, &g_relay, now);
    CHECK(view.meta == BREATH_META_OK);
    CHECK(auto_heat_eligible(now));

    /* Relay age at receipt includes ten seconds since the report. A later delta omits the bed. */
    g_printer.bed_received_us = 61000000;
    g_printer.last_report_us = 51000000;
    g_printer.bed_field.age_s = 13;
    g_printer.bed_lag_s = 13;
    CHECK(auto_heat_eligible(107999999));
    CHECK(!auto_heat_eligible(108000000));
    g_printer.last_report_us = 107000000;
    g_printer.bed_field = (pd_printer_field_t){.state = PD_FIELD_MISSING};
    CHECK(auto_heat_eligible(107999999));
    CHECK(!auto_heat_eligible(108000000));

    /* A rev-3 follower has no material data. */
    fill_auto_printer("ABS", PD_FIELD_FRESH);
    g_relay.rev = 3;
    breath_printer_view_update(&view, &g_printer, &g_relay, now);
    CHECK(view.meta == BREATH_META_OLD_RELAY);
    CHECK(!auto_heat_eligible(now));

    /* A rev-4 follower with an unconfirmed material field does not heat. */
    g_relay.rev = 4;
    fill_auto_printer("ABS", PD_FIELD_UNCONFIRMED);
    breath_printer_view_update(&view, &g_printer, &g_relay, now);
    CHECK(view.meta == BREATH_META_UNCONFIRMED);
    CHECK(!auto_heat_eligible(now));

    /* Direct PLA is confirmed but not heat-capable. */
    fill_auto_printer("PLA", PD_FIELD_FRESH);
    memset(&g_relay, 0, sizeof(g_relay));
    g_relay.role = PD_RELAY_DIRECT;
    breath_printer_view_update(&view, &g_printer, &g_relay, now);
    CHECK(view.meta == BREATH_META_OK);
    CHECK(!auto_heat_eligible(now));

    /* The 60 s report age: 59999999 us is live, 60000000 us is held. */
    fill_auto_printer("ABS", PD_FIELD_FRESH);
    g_printer.last_report_us = now - 59999999;
    g_printer.bed_received_us = now - 59999999;
    breath_printer_view_update(&view, &g_printer, &g_relay, now);
    CHECK(view.live);
    CHECK(auto_heat_eligible(now));
    g_printer.last_report_us = now - 60000000;
    breath_printer_view_update(&view, &g_printer, &g_relay, now);
    CHECK(!view.live);
    CHECK(!auto_heat_eligible(now));
    /* A report timestamp ahead of the clock is not live: the subtraction is never allowed to wrap. */
    g_printer.last_report_us = now + 1;
    breath_printer_view_update(&view, &g_printer, &g_relay, now);
    CHECK(!view.live);

    /* A field without data is missing, never fresh. */
    breath_printer_view_init(&view);
    CHECK(view.phase.state == BREATH_FIELD_MISSING);
    CHECK(view.bed.state == BREATH_FIELD_MISSING);
    CHECK(view.tray.state == BREATH_FIELD_MISSING);
    CHECK(view.material_field.state == BREATH_FIELD_MISSING);
    CHECK(view.meta == BREATH_META_NONE);
}

/*
 * Contract: the heater material meta member names each metadata state with its own UI word (ui/src/screens/Heater.tsx
 * handles ok, missing, unconfirmed, old_relay, and unknown). Defect: unconfirmed and old_relay folded into unknown or
 * missing, so the UI showed the wrong material hint. Why no stronger test: the field-set test checks only that the
 * meta member exists, not its value per state.
 */
static void test_material_meta_words(void)
{
    static const struct {
        breath_material_meta_t meta; /* Snapshot metadata state. */
        const char *word;            /* Expected wire word. */
    } k_cases[] = {
        {BREATH_META_OK, "ok"},
        {BREATH_META_MISSING, "missing"},
        {BREATH_META_UNCONFIRMED, "unconfirmed"},
        {BREATH_META_OLD_RELAY, "old_relay"},
        {BREATH_META_UNKNOWN, "unknown"},
    };
    size_t i; /* Case index. */

    for (i = 0; i < sizeof(k_cases) / sizeof(k_cases[0]); i++) {
        pd_ext_state_capture_t capture; /* Snapshot capture. */
        pd_settings_t settings = {0};   /* Minimal settings. */
        cJSON *root;                    /* State document. */
        cJSON *meta;                    /* material.meta member. */

        fill_snapshot();
        g_snap.material.meta = k_cases[i].meta;
        memset(&capture, 0, sizeof(capture));
        pd_ext_state_capture(&capture);
        root = cJSON_CreateObject();
        CHECK(root != NULL);
        settings.heater.filter_life_h = 500;
        CHECK(pd_ext_state_json(root, &settings, &k_net, &capture, 100000000));
        meta = cJSON_GetObjectItemCaseSensitive(
            cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "heater"), "material"), "meta");
        CHECK(cJSON_IsString(meta) && strcmp(meta->valuestring, k_cases[i].word) == 0);
        cJSON_Delete(root);
    }
}

int main(void)
{
    test_heater_state_field_set();
    test_material_meta_words();
    test_printer_state_field_set();
    test_faults_list();
    test_history_wire_values();
    test_auto_adapter_direct_rev4_rev3();
    printf("breath_native: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
