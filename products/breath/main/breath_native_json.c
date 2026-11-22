/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure serializers of the Breath native state, history, and fault documents (UI contract 2.0, 4.2, and 7.4).
 * The functions read copied snapshots only and add members to caller-owned cJSON trees.
 * Owner: Breath product. Contract: system contract 7 and 8; UI contract 2.0, 4.2, 7.4; amendments U8 and U9.
 */
#include <math.h>
#include <stddef.h>

#include "cJSON.h"

#include "breath_native_json.h"

/** Wire names of breath_mode_t, in enum order, for the state and fault documents. */
static const char *const k_mode_names[] = {"auto", "on", "dry", "off"};

/** Returns the wire name of a heater mode, or "off" for an unknown value. */
static const char *mode_name(breath_mode_t mode)
{
    return (mode >= BREATH_MODE_AUTO && mode <= BREATH_MODE_OFF) ? k_mode_names[mode] : "off";
}

/** Returns the UI fault name of one sensor channel, or NULL when the channel has no fault (UI contract 2.0). */
static const char *sensor_fault_name(breath_ntc_fault_t fault, breath_table_range_t range)
{
    switch (fault) {
    case BREATH_NTC_FAULT_NONE:
        /* A table end is reported as the bound fault only when no conversion fault exists. */
        return (range == BREATH_TABLE_COLD_BOUND || range == BREATH_TABLE_HOT_BOUND) ? "bound" : NULL;
    case BREATH_NTC_FAULT_OPEN:
        return "open";
    case BREATH_NTC_FAULT_SHORT:
        return "short";
    case BREATH_NTC_FAULT_READ_ERROR:
    case BREATH_NTC_FAULT_CALIBRATION_ERROR:
    case BREATH_NTC_FAULT_CONVERSION_ERROR:
        return "adc";
    default:
        return "adc";
    }
}

/** Returns the UI material metadata word: ok, missing, or unknown (amendment U5). */
static const char *meta_word(breath_material_meta_t meta)
{
    if (meta == BREATH_META_OK) {
        return "ok";
    }
    if (meta == BREATH_META_MISSING || meta == BREATH_META_OLD_RELAY) {
        return "missing";
    }
    return "unknown";
}

/** Adds a deci-degree temperature in degrees, or null for the invalid sentinel. Returns false on failure. */
static bool add_deci(cJSON *obj, const char *name, int16_t deci)
{
    if (deci == BREATH_DECI_INVALID) {
        return cJSON_AddNullToObject(obj, name) != NULL;
    }
    return cJSON_AddNumberToObject(obj, name, (double)deci / 10.0) != NULL;
}

/** Adds an integer member when have is true, else null. Returns false on failure. */
static bool add_int_or_null(cJSON *obj, const char *name, bool have, double value)
{
    return (have ? cJSON_AddNumberToObject(obj, name, value) : cJSON_AddNullToObject(obj, name)) != NULL;
}

/** Adds a double member when have is true, else null. Returns false on failure. */
static bool add_float_or_null(cJSON *obj, const char *name, bool have, double value)
{
    return (have ? cJSON_AddNumberToObject(obj, name, value) : cJSON_AddNullToObject(obj, name)) != NULL;
}

/** Adds one sensor channel object (UI contract 2.0). Returns false on failure. */
static bool add_sensor(cJSON *parent, const char *name, const breath_sensor_view_t *view)
{
    cJSON *node = cJSON_AddObjectToObject(parent, name); /* Channel object. */
    const char *fault = sensor_fault_name(view->fault, view->table_range); /* UI fault name. */
    bool ok = node != NULL; /* Result. */

    if (node == NULL) {
        return false;
    }
    ok = ok && add_float_or_null(node, "c", view->valid && view->calibrated_valid, view->c);
    ok = ok && add_float_or_null(node, "raw_c", view->raw_valid, view->raw_c);
    ok = ok && cJSON_AddBoolToObject(node, "valid", view->valid) != NULL;
    ok = ok && cJSON_AddNumberToObject(node, "age_ms", (double)view->age_ms) != NULL;
    ok = ok && (fault != NULL ? cJSON_AddStringToObject(node, "fault", fault)
                              : cJSON_AddNullToObject(node, "fault")) != NULL;
    return ok;
}

/** Adds one printer field object (UI contract 5.2). Returns false on failure. */
static bool add_field(cJSON *parent, const char *name, breath_field_state_t state, uint32_t age_s)
{
    cJSON *node = cJSON_AddObjectToObject(parent, name); /* Field object. */
    bool ok; /* Result. */

    if (node == NULL) {
        return false;
    }
    ok = cJSON_AddStringToObject(node, "state", breath_field_state_name(state)) != NULL;
    ok = ok && (state == BREATH_FIELD_MISSING
                    ? cJSON_AddNullToObject(node, "age_s") != NULL
                    : cJSON_AddNumberToObject(node, "age_s", (double)age_s) != NULL);
    return ok;
}

bool breath_native_heater_json(cJSON *root, const breath_snapshot_t *snap)
{
    cJSON *node;      /* Heater object. */
    cJSON *target;    /* Target object. */
    cJSON *dry;       /* Dry object. */
    cJSON *material;  /* Material object. */
    cJSON *job;       /* Job class array. */
    cJSON *filter;    /* Filter object. */
    cJSON *fault;     /* Fault object. */
    cJSON *clear;     /* Fault-clear object. */
    cJSON *leds;      /* LED object. */
    cJSON *point;     /* Graph point object. */
    const char *inhibit; /* Inhibit wire name or NULL. */
    const char *code;    /* Fault wire name or NULL. */
    uint8_t i;           /* Job class index. */
    bool ok = true;      /* Result. */

    if (root == NULL || snap == NULL) {
        return false;
    }
    node = cJSON_AddObjectToObject(root, "heater");
    if (node == NULL) {
        return false;
    }
    inhibit = snap->have_inhibit ? breath_inhibit_name(snap->inhibit) : NULL;
    code = breath_fault_name(snap->fault.code);
    ok = ok && cJSON_AddStringToObject(node, "mode", mode_name(snap->mode)) != NULL;
    ok = ok && cJSON_AddStringToObject(node, "selected", mode_name(snap->selected)) != NULL;
    ok = ok && cJSON_AddBoolToObject(node, "enabled", snap->enabled) != NULL;
    ok = ok && cJSON_AddStringToObject(node, "op", breath_op_name(snap->op)) != NULL;
    ok = ok && cJSON_AddStringToObject(node, "reason", breath_reason_name(snap->reason)) != NULL;
    ok = ok && (inhibit != NULL ? cJSON_AddStringToObject(node, "inhibit", inhibit)
                                : cJSON_AddNullToObject(node, "inhibit")) != NULL;

    target = ok ? cJSON_AddObjectToObject(node, "target") : NULL;
    if (target == NULL) {
        return false;
    }
    ok = add_int_or_null(target, "eff_c", snap->target.valid, (double)snap->target.eff_c);
    ok = ok && cJSON_AddStringToObject(target, "src", breath_target_source_name(snap->target.src)) != NULL;
    ok = ok && cJSON_AddNumberToObject(target, "shared_c", (double)snap->target.shared_c) != NULL;
    ok = ok && add_int_or_null(target, "class_c", snap->target.class_valid, (double)snap->target.class_c);

    ok = ok && add_sensor(node, "chamber", &snap->chamber);
    ok = ok && add_sensor(node, "element", &snap->element);
    ok = ok && cJSON_AddBoolToObject(node, "heater_on", snap->heater_on) != NULL;
    ok = ok && cJSON_AddBoolToObject(node, "blower_on", snap->blower_on) != NULL;
    ok = ok && cJSON_AddBoolToObject(node, "foldback", snap->foldback) != NULL;

    dry = ok ? cJSON_AddObjectToObject(node, "dry") : NULL;
    if (dry == NULL) {
        return false;
    }
    ok = cJSON_AddStringToObject(dry, "preset", breath_dry_preset_name(snap->dry.preset)) != NULL;
    ok = ok && cJSON_AddNumberToObject(dry, "target_c", (double)snap->dry.target_c) != NULL;
    ok = ok && cJSON_AddNumberToObject(dry, "hours", (double)snap->dry.hours) != NULL;
    ok = ok && cJSON_AddBoolToObject(dry, "running", snap->dry.running) != NULL;
    ok = ok && add_int_or_null(dry, "left_s", snap->dry.have_left, snap->dry.left_s);
    ok = ok && add_int_or_null(dry, "total_s", snap->dry.have_total, snap->dry.total_s);

    ok = ok && add_int_or_null(node, "session_left_s", snap->have_session_left, snap->session_left_s);
    ok = ok && add_int_or_null(node, "purge_left_s", snap->have_purge_left, snap->purge_left_s);
    ok = ok && add_int_or_null(node, "cool_s", snap->have_cool, snap->cool_s);

    material = ok ? cJSON_AddObjectToObject(node, "material") : NULL;
    if (material == NULL) {
        return false;
    }
    ok = cJSON_AddStringToObject(material, "name", snap->material.name) != NULL;
    ok = ok && cJSON_AddStringToObject(material, "cls", breath_class_name(snap->material.cls)) != NULL;
    ok = ok && cJSON_AddBoolToObject(material, "heat", snap->material.heat) != NULL;
    ok = ok && cJSON_AddNumberToObject(material, "cls_target_c", (double)snap->material.cls_target_c) != NULL;
    job = ok ? cJSON_AddArrayToObject(material, "job") : NULL;
    if (job == NULL) {
        return false;
    }
    for (i = 0; i < snap->material.job_count && i < BREATH_MATERIAL_CLASS_COUNT; i++) {
        cJSON *cls = cJSON_CreateString(breath_class_name(snap->material.job[i])); /* Class name. */

        if (cls == NULL || !cJSON_AddItemToArray(job, cls)) {
            cJSON_Delete(cls);
            return false;
        }
    }
    ok = ok && cJSON_AddBoolToObject(material, "job_lock", snap->material.job_lock) != NULL;
    ok = ok && cJSON_AddStringToObject(material, "meta", meta_word(snap->material.meta)) != NULL;

    filter = ok ? cJSON_AddObjectToObject(node, "filter") : NULL;
    if (filter == NULL) {
        return false;
    }
    ok = add_float_or_null(filter, "used_h", snap->filter.used_valid, (double)snap->filter.used_h);
    ok = ok && add_float_or_null(filter, "left_h", snap->filter.left_valid, (double)snap->filter.left_h);
    ok = ok && cJSON_AddNumberToObject(filter, "life_h", (double)snap->filter.life_h) != NULL;
    ok = ok && cJSON_AddBoolToObject(filter, "due", snap->filter.due) != NULL;
    ok = ok && cJSON_AddBoolToObject(filter, "persist_ok", snap->filter.persist_ok) != NULL;

    fault = ok ? cJSON_AddObjectToObject(node, "fault") : NULL;
    if (fault == NULL) {
        return false;
    }
    ok = (code != NULL ? cJSON_AddStringToObject(fault, "code", code)
                       : cJSON_AddNullToObject(fault, "code")) != NULL;
    ok = ok && add_int_or_null(fault, "seq", snap->fault.have_seq, snap->fault.seq);
    ok = ok && cJSON_AddBoolToObject(fault, "persist_ok", snap->fault.persist_ok) != NULL;
    clear = ok ? cJSON_AddObjectToObject(fault, "clear") : NULL;
    if (clear == NULL) {
        return false;
    }
    ok = cJSON_AddBoolToObject(clear, "ready", snap->fault.clear.ready) != NULL;
    ok = ok && (snap->fault.clear.have_block
                    ? cJSON_AddStringToObject(clear, "block", snap->fault.clear.block)
                    : cJSON_AddNullToObject(clear, "block")) != NULL;
    ok = ok && add_int_or_null(clear, "wait_s", snap->fault.clear.have_wait, snap->fault.clear.wait_s);
    ok = ok && cJSON_AddBoolToObject(clear, "ack", snap->fault.clear.ack) != NULL;

    leds = ok ? cJSON_AddObjectToObject(node, "leds") : NULL;
    if (leds == NULL) {
        return false;
    }
    ok = cJSON_AddStringToObject(leds, "auto", breath_led_name(snap->leds[0])) != NULL;
    ok = ok && cJSON_AddStringToObject(leds, "on", breath_led_name(snap->leds[1])) != NULL;
    ok = ok && cJSON_AddStringToObject(leds, "dry", breath_led_name(snap->leds[2])) != NULL;
    ok = ok && cJSON_AddStringToObject(leds, "power", breath_led_name(snap->leds[3])) != NULL;

    ok = ok && cJSON_AddNumberToObject(node, "boot_id", (double)snap->boot_id) != NULL;
    ok = ok && cJSON_AddNumberToObject(node, "seq", (double)snap->seq) != NULL;
    if (!ok) {
        return false;
    }
    if (snap->seq == 0u) {
        return cJSON_AddNullToObject(node, "point") != NULL;
    }
    point = cJSON_AddObjectToObject(node, "point");
    if (point == NULL) {
        return false;
    }
    ok = cJSON_AddNumberToObject(point, "s", (double)snap->point.s) != NULL;
    ok = ok && add_deci(point, "c", snap->point.c);
    ok = ok && add_deci(point, "e", snap->point.e);
    ok = ok && add_deci(point, "t", snap->point.t);
    ok = ok && cJSON_AddNumberToObject(point, "f", (double)snap->point.f) != NULL;
    return ok;
}

bool breath_native_printer_json(cJSON *root, const pd_settings_t *settings, const breath_snapshot_t *snap,
                                const pd_printer_snapshot_t *printer, const pd_relay_status_t *relay,
                                int64_t now_us)
{
    char stage_text[32]; /* Stage text of the raw stage code. */
    cJSON *node;         /* Printer object. */
    cJSON *tray;         /* Tray object. */
    cJSON *fields;       /* Field object. */
    int64_t age_s;       /* Age of the last valid report. */
    bool ok = true;      /* Result. */

    if (root == NULL || settings == NULL || snap == NULL || printer == NULL || relay == NULL) {
        return false;
    }
    node = cJSON_AddObjectToObject(root, "printer");
    if (node == NULL) {
        return false;
    }
    ok = cJSON_AddStringToObject(node, "source", pd_source_name(printer->source)) != NULL;
    ok = ok && cJSON_AddStringToObject(node, "link", pd_link_name(printer->link)) != NULL;
    ok = ok && cJSON_AddStringToObject(node, "phase", pd_phase_name(printer->phase)) != NULL;
    ok = ok && add_int_or_null(node, "progress", printer->progress >= 0, (double)printer->progress);
    ok = ok && add_int_or_null(node, "remaining_min", printer->remaining_min >= 0,
                               (double)printer->remaining_min);
    ok = ok && add_int_or_null(node, "layer", printer->layer >= 0, (double)printer->layer);
    ok = ok && add_int_or_null(node, "total_layers", printer->total_layers >= 0,
                               (double)printer->total_layers);
    ok = ok && add_float_or_null(node, "nozzle", isfinite(printer->nozzle), (double)printer->nozzle);
    ok = ok && add_float_or_null(node, "nozzle_target", isfinite(printer->nozzle_target),
                                 (double)printer->nozzle_target);
    ok = ok && add_float_or_null(node, "bed", isfinite(printer->bed), (double)printer->bed);
    ok = ok && add_float_or_null(node, "bed_target", isfinite(printer->bed_target),
                                 (double)printer->bed_target);
    ok = ok && add_int_or_null(node, "fan", printer->fan >= 0, (double)printer->fan);
    ok = ok && cJSON_AddNumberToObject(node, "stage", (double)printer->stage) != NULL;
    ok = ok && cJSON_AddStringToObject(node, "stage_text",
                                       pd_stage_text(printer->stage, stage_text, sizeof(stage_text))) != NULL;
    ok = ok && cJSON_AddBoolToObject(node, "error", printer->error) != NULL;
    ok = ok && cJSON_AddBoolToObject(node, "warning", printer->warning) != NULL;
    ok = ok && cJSON_AddNumberToObject(node, "print_error", (double)printer->print_error) != NULL;
    ok = ok && cJSON_AddStringToObject(node, "job", printer->job) != NULL;
    age_s = 0;
    if (printer->last_report_us > 0) {
        age_s = (now_us - printer->last_report_us) / 1000000;
        if (age_s < 0) {
            age_s = 0;
        }
    }
    ok = ok && (printer->last_report_us > 0 ? cJSON_AddNumberToObject(node, "age_s", (double)age_s)
                                            : cJSON_AddNullToObject(node, "age_s")) != NULL;
    ok = ok && cJSON_AddStringToObject(node, "name", settings->printer.pr_name) != NULL;
    ok = ok && cJSON_AddStringToObject(node, "model", settings->printer.pr_model) != NULL;
    ok = ok && cJSON_AddStringToObject(node, "serial", settings->printer.pr_serial) != NULL;
    ok = ok && cJSON_AddStringToObject(node, "ip", settings->printer.pr_ip) != NULL;
    ok = ok && cJSON_AddStringToObject(node, "relay", pd_relay_role_name(relay->role)) != NULL;
    ok = ok && cJSON_AddStringToObject(node, "relay_ip", relay->peer_ip) != NULL;
    ok = ok && add_int_or_null(node, "relay_rssi", relay->peer_rssi != -128, (double)relay->peer_rssi);
    ok = ok && add_int_or_null(node, "rssi_smooth", relay->self_rssi != -128, (double)relay->self_rssi);

    tray = ok ? cJSON_AddObjectToObject(node, "tray") : NULL;
    if (tray == NULL) {
        return false;
    }
    ok = cJSON_AddStringToObject(tray, "kind", printer->tray_kind == PD_TRAY_AMS ? "ams"
                                          : printer->tray_kind == PD_TRAY_EXT ? "ext" : "none") != NULL;
    ok = ok && add_int_or_null(tray, "ams", printer->tray_kind == PD_TRAY_AMS && printer->tray_ams >= 0,
                               (double)printer->tray_ams);
    ok = ok && add_int_or_null(tray, "slot", printer->tray_kind == PD_TRAY_AMS && printer->tray_slot >= 0,
                               (double)printer->tray_slot);
    ok = ok && cJSON_AddStringToObject(node, "material", printer->material) != NULL;
    ok = ok && add_float_or_null(node, "chamber", printer->chamber_valid, (double)printer->chamber_c);
    ok = ok && add_int_or_null(node, "relay_rev", snap->relay_rev_valid, snap->relay_rev);

    fields = ok ? cJSON_AddObjectToObject(node, "fields") : NULL;
    if (fields == NULL) {
        return false;
    }
    /* pd_field_state_t and breath_field_state_t share the frozen wire order of UI contract 5.2. */
    ok = add_field(fields, "phase", (breath_field_state_t)printer->phase_field.state, printer->phase_field.age_s);
    ok = ok && add_field(fields, "bed", (breath_field_state_t)printer->bed_field.state, printer->bed_field.age_s);
    ok = ok && add_field(fields, "tray", (breath_field_state_t)printer->tray_field.state, printer->tray_field.age_s);
    ok = ok && add_field(fields, "material", (breath_field_state_t)printer->material_field.state, printer->material_field.age_s);
    return ok;
}

bool breath_native_history_json(cJSON *root, const breath_history_page_t *page)
{
    cJSON *points; /* Point array. */
    uint32_t i;    /* Point index. */
    bool ok = true; /* Result. */

    if (root == NULL || page == NULL) {
        return false;
    }
    ok = cJSON_AddNumberToObject(root, "boot_id", (double)page->boot_id) != NULL;
    ok = ok && cJSON_AddNumberToObject(root, "interval_s", 1) != NULL;
    ok = ok && cJSON_AddNumberToObject(root, "next", (double)page->next) != NULL;
    ok = ok && cJSON_AddBoolToObject(root, "lost", page->lost) != NULL;
    points = ok ? cJSON_AddArrayToObject(root, "points") : NULL;
    if (points == NULL) {
        return false;
    }
    for (i = 0; i < page->count && i < sizeof(page->points) / sizeof(page->points[0]); i++) {
        cJSON *point = cJSON_CreateObject(); /* One point. */
        const breath_point_t *p = &page->points[i]; /* Source point. */

        if (point == NULL) {
            return false;
        }
        ok = cJSON_AddNumberToObject(point, "s", (double)p->s) != NULL;
        ok = ok && add_deci(point, "c", p->c);
        ok = ok && add_deci(point, "e", p->e);
        ok = ok && add_deci(point, "t", p->t);
        ok = ok && cJSON_AddNumberToObject(point, "f", (double)p->f) != NULL;
        if (!ok) {
            cJSON_Delete(point);
            return false;
        }
        if (!cJSON_AddItemToArray(points, point)) {
            cJSON_Delete(point);
            return false;
        }
    }
    return true;
}

bool breath_native_faults_json(cJSON *root, const breath_faults_record_t *record, const breath_snapshot_t *snap)
{
    cJSON *faults; /* Fault array. */
    uint8_t i;     /* Entry index. */
    bool ok = true; /* Result. */

    if (root == NULL || record == NULL || snap == NULL) {
        return false;
    }
    ok = cJSON_AddNumberToObject(root, "boot_id", (double)snap->boot_id) != NULL;
    ok = ok && cJSON_AddBoolToObject(root, "persist_ok", snap->fault.persist_ok) != NULL;
    faults = ok ? cJSON_AddArrayToObject(root, "faults") : NULL;
    if (faults == NULL) {
        return false;
    }
    for (i = 0; i < record->count && i < BREATH_FAULT_HISTORY_MAX; i++) {
        const breath_fault_entry_t *e = &record->entries[i]; /* Source entry. */
        const char *code = breath_fault_name(e->code);       /* Wire code. */
        cJSON *item = cJSON_CreateObject();                  /* Entry object. */
        cJSON *m;                                            /* Measurement object. */
        uint8_t j;                                           /* Measurement index. */

        if (item == NULL) {
            return false;
        }
        ok = cJSON_AddNumberToObject(item, "seq", (double)e->seq) != NULL;
        ok = ok && cJSON_AddStringToObject(item, "code", code != NULL ? code : "none") != NULL;
        ok = ok && cJSON_AddNumberToObject(item, "boot", (double)e->boot_id) != NULL;
        ok = ok && cJSON_AddNumberToObject(item, "up_s", (double)e->uptime_s) != NULL;
        ok = ok && cJSON_AddStringToObject(item, "mode", mode_name(e->mode)) != NULL;
        ok = ok && cJSON_AddNumberToObject(item, "target_c", (double)e->target_c) != NULL;
        ok = ok && add_deci(item, "ch_c", e->chamber_ok ? e->chamber_dc : BREATH_DECI_INVALID);
        ok = ok && add_deci(item, "el_c", e->element_ok ? e->element_dc : BREATH_DECI_INVALID);
        ok = ok && cJSON_AddBoolToObject(item, "ch_ok", e->chamber_ok) != NULL;
        ok = ok && cJSON_AddBoolToObject(item, "el_ok", e->element_ok) != NULL;
        ok = ok && cJSON_AddBoolToObject(item, "heat", e->heater_on) != NULL;
        ok = ok && cJSON_AddBoolToObject(item, "air", e->blower_on) != NULL;
        m = ok ? cJSON_AddObjectToObject(item, "m") : NULL;
        if (m == NULL) {
            cJSON_Delete(item);
            return false;
        }
        for (j = 0; j < e->measurement_count && j < BREATH_FAULT_MEASUREMENT_MAX; j++) {
            cJSON *measurement; /* One measurement object. */

            if (!e->measurements[j].valid) {
                continue;
            }
            measurement = cJSON_CreateObject();
            if (measurement == NULL || cJSON_AddNumberToObject(measurement, "v", e->measurements[j].value) == NULL ||
                cJSON_AddBoolToObject(measurement, "ok", true) == NULL ||
                !cJSON_AddItemToObject(m, e->measurements[j].name, measurement)) {
                cJSON_Delete(measurement);
                cJSON_Delete(item);
                return false;
            }
        }
        if (!ok || !cJSON_AddItemToArray(faults, item)) {
            cJSON_Delete(item);
            return false;
        }
    }
    return true;
}
