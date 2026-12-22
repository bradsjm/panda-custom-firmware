/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Printer name tables: wire names of the phases, link states, sharing roles, and sources, and the stage texts.
 * Owner: light extension. Contract: pd.h "Name tables". The code was moved from pd_state.c.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"

#include "pd.h"

/** Wire names of the phases, indexed by pd_phase_t. */
static const char *const s_phase_names[] = {
    "unknown", "idle", "preparing", "printing", "paused", "finished", "failed",
};

/** Wire names of the link states, indexed by pd_link_t. */
static const char *const s_link_names[] = {
    "off", "connecting", "live", "stale", "offline", "auth_failed", "waiting",
};

/** Wire names of the printer-data sharing roles, indexed by pd_relay_role_t. */
static const char *const s_relay_role_names[] = {
    "off", "listen", "claim", "direct", "follow",
};

/** Wire names of the sources, indexed by pd_source_t. Shared with the settings codec. */
const char *const pd_source_names[] = {"none", "bambu", "ha", "ddp"};

/** Number of elements of a static array. */
#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))

/**
 * Finds a name in a table and returns its index, or -1 when the name is absent.
 * Used by every parse function below.
 */
static int name_index(const char *const *table, size_t count, const char *name)
{
    size_t i; /* Table index. */

    if (name == NULL) {
        return -1;
    }
    for (i = 0; i < count; i++) {
        if (strcmp(table[i], name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

const char *pd_phase_name(pd_phase_t p)
{
    return ((unsigned)p < COUNT_OF(s_phase_names)) ? s_phase_names[p] : "unknown";
}

bool pd_phase_parse(const char *name, pd_phase_t *out)
{
    int idx = name_index(s_phase_names, COUNT_OF(s_phase_names), name); /* Table index or -1. */

    if (idx < 0 || out == NULL) {
        return false;
    }
    *out = (pd_phase_t)idx;
    return true;
}

const char *pd_link_name(pd_link_t l)
{
    return ((unsigned)l < COUNT_OF(s_link_names)) ? s_link_names[l] : "off";
}

const char *pd_relay_role_name(pd_relay_role_t r)
{
    return ((unsigned)r < COUNT_OF(s_relay_role_names)) ? s_relay_role_names[r] : "off";
}

const char *pd_source_name(pd_source_t s)
{
    return ((unsigned)s < COUNT_OF(pd_source_names)) ? pd_source_names[s] : "none";
}

/** One known Bambu stg_cur value and its plain-language text. */
typedef struct {
    int16_t stage;     /**< Raw stg_cur value. */
    const char *text;  /**< Text shown to the user. */
} stage_entry_t;

/** Known stg_cur texts. Values come from community protocol observations, not from Bambu. */
static const stage_entry_t s_stages[] = {
    {1, "Auto bed leveling"},
    {2, "Heatbed preheating"},
    {3, "Sweeping XY mech mode"},
    {4, "Changing filament"},
    {5, "Paused (M400)"},
    {6, "Paused: filament ran out"},
    {7, "Heating hotend"},
    {8, "Calibrating extrusion"},
    {9, "Scanning bed surface"},
    {10, "Inspecting first layer"},
    {11, "Identifying build plate type"},
    {12, "Calibrating micro lidar"},
    {13, "Homing toolhead"},
    {14, "Cleaning nozzle tip"},
    {15, "Checking extruder temperature"},
    {16, "Paused by user"},
    {17, "Paused: front cover fell off"},
    {18, "Calibrating lidar"},
    {19, "Paused: nozzle temperature problem"},
    {20, "Paused: bed temperature problem"},
    {21, "Unloading filament"},
    {22, "Paused (skipped step)"},
    {23, "Loading filament"},
    {24, "Calibrating motor noise"},
    {25, "Paused: AMS lost"},
    {26, "Paused: heat break fan too slow"},
    {27, "Paused: chamber temperature problem"},
    {28, "Cooling chamber"},
    {29, "Paused by custom G-code"},
    {30, "Showing motor noise"},
    {31, "Paused: nozzle clumping"},
    {32, "Paused: cutter problem"},
    {33, "Paused: first layer problem"},
    {34, "Paused: nozzle clog"},
};

bool pd_phase_from_name(const char *s, pd_phase_t *out)
{
    /** Phase wire names in enum order. */
    static const char *const names[] = {"unknown", "idle", "preparing", "printing", "paused", "finished", "failed"};
    /* Table index. */
    size_t i;

    if (s == NULL || out == NULL) {
        return false;
    }
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(s, names[i]) == 0) {
            *out = (pd_phase_t)i;
            return true;
        }
    }
    return false;
}

const char *pd_stage_text(int16_t stage, char *buf, size_t len)
{
    size_t i; /* Table index. */

    if (buf == NULL || len == 0) {
        return "";
    }
    buf[0] = '\0';
    if (stage <= 0 || stage == 255) {
        return buf;
    }
    for (i = 0; i < COUNT_OF(s_stages); i++) {
        if (s_stages[i].stage == stage) {
            snprintf(buf, len, "%s", s_stages[i].text);
            return buf;
        }
    }
    snprintf(buf, len, "Stage %d", (int)stage);
    return buf;
}

/* ------------------------------------------------------------------------------------------
 * Shared printer state serializer. The light and heater state documents share it.
 * ---------------------------------------------------------------------------------------- */

/** Adds a string member, substituting an empty string for NULL. */
static void state_add_string(cJSON *object, const char *name, const char *value)
{
    cJSON_AddStringToObject(object, name, value != NULL ? value : "");
}

/** Adds an integer member, or null when the value is negative. */
static void state_add_int_or_null(cJSON *object, const char *name, int32_t value)
{
    if (value < 0) {
        cJSON_AddNullToObject(object, name);
    } else {
        cJSON_AddNumberToObject(object, name, (double)value);
    }
}

/** Adds an RSSI member in dBm, or null when the value is -128 (unknown). */
static void state_add_rssi_or_null(cJSON *object, const char *name, int8_t dbm)
{
    if (dbm == INT8_MIN) {
        cJSON_AddNullToObject(object, name);
    } else {
        cJSON_AddNumberToObject(object, name, (double)dbm);
    }
}

/**
 * Adds a temperature member rounded to 0.1, or null when the value is not finite. The rounding removes the float to
 * double noise (220.4f prints as 220.39999389648438) from the web and Home Assistant documents.
 */
static void state_add_float_or_null(cJSON *object, const char *name, float value)
{
    if (isfinite(value)) {
        cJSON_AddNumberToObject(object, name, round((double)value * 10.0) / 10.0);
    } else {
        cJSON_AddNullToObject(object, name);
    }
}

bool pd_printer_state_json(struct cJSON *node, const pd_settings_t *s, const pd_printer_snapshot_t *p,
                           const pd_relay_status_t *r, uint32_t full_wait_s, int64_t now_us)
{
    /* Text of the current printer stage. */
    char stage_text[32];

    if (node == NULL || s == NULL || p == NULL || r == NULL) {
        return false;
    }
    state_add_string(node, "source", pd_source_name(p->source));
    state_add_string(node, "link", pd_link_name(p->link));
    state_add_string(node, "phase", pd_phase_name(p->phase));
    state_add_int_or_null(node, "progress", p->progress);
    state_add_int_or_null(node, "fan", p->fan);
    state_add_int_or_null(node, "remaining_min", p->remaining_min);
    state_add_int_or_null(node, "layer", p->layer);
    state_add_int_or_null(node, "total_layers", p->total_layers);
    state_add_float_or_null(node, "nozzle", p->nozzle);
    state_add_float_or_null(node, "nozzle_target", p->nozzle_target);
    state_add_float_or_null(node, "bed", p->bed);
    state_add_float_or_null(node, "bed_target", p->bed_target);
    state_add_int_or_null(node, "stage", (int32_t)p->stage);
    state_add_string(node, "stage_text", pd_stage_text(p->stage, stage_text, sizeof(stage_text)));
    cJSON_AddBoolToObject(node, "error", p->error);
    cJSON_AddBoolToObject(node, "warning", p->warning);
#ifdef PD_FAMILY_LIGHT
    if (p->warning && p->warning_code_valid) {
        char hms[20]; /**< Four groups of four hex digits, attr first, as Bambu Lab lists HMS codes. */
        snprintf(hms, sizeof(hms), "%04X-%04X-%04X-%04X", (unsigned)(p->warning_attr >> 16),
                 (unsigned)(p->warning_attr & 0xFFFFu), (unsigned)(p->warning_code >> 16),
                 (unsigned)(p->warning_code & 0xFFFFu));
        cJSON_AddStringToObject(node, "warning_code", hms);
    } else {
        cJSON_AddNullToObject(node, "warning_code");
    }
#endif
    cJSON_AddNumberToObject(node, "print_error", (double)p->print_error);
    state_add_string(node, "job", p->job);
    if (p->last_report_us <= 0) {
        cJSON_AddNullToObject(node, "age_s");
    } else {
        /* Age of the last valid report in seconds, never negative. */
        int64_t age_s = (now_us - p->last_report_us) / 1000000;

        if (age_s < 0) {
            age_s = 0;
        }
        cJSON_AddNumberToObject(node, "age_s", (double)age_s);
    }
    cJSON_AddNumberToObject(node, "full_wait_s", (double)full_wait_s);
    state_add_string(node, "name", s->printer.pr_name);
    state_add_string(node, "model", s->printer.pr_model);
    state_add_string(node, "serial", s->printer.pr_serial);
    state_add_string(node, "ip", s->printer.pr_ip);
    state_add_string(node, "relay", pd_relay_role_name(r->role));
    state_add_string(node, "relay_ip", r->peer_ip);
    state_add_rssi_or_null(node, "relay_rssi", r->peer_rssi);
    state_add_rssi_or_null(node, "rssi_smooth", r->self_rssi);
    return true;
}
