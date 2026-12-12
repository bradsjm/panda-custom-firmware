/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Adapter from the shared printer snapshot to the pure Breath printer view. It copies the shared values that Breath
 * policy needs: link liveness under the 60 s report age, the active spool and material, the printer chamber, and the
 * four heater-critical field records with their ages. It never invents a fresh value.
 * Owner: Breath product, Slice B integration. Contract: system contract 5 and 10.2.
 */
#include <math.h>
#include <string.h>

#include "breath_printer.h"

/** Report age at which the view stops being live, in microseconds. */
#define BREATH_PRINTER_LIVE_US (BREATH_PRINTER_STALE_S * 1000000ll)

bool breath_printer_bound(const pd_settings_t *settings)
{
    /* The same rule that decides whether the Bambu client connects (components/pd_common/pd_printer.c:364). */
    return settings != NULL && settings->printer.source == PD_SRC_BAMBU && settings->printer.pr_serial[0] != '\0' &&
           settings->printer.pr_ip[0] != '\0' && settings->printer.pr_code[0] != '\0';
}

/** Maps one shared tray kind to the Breath tray kind. */
static breath_tray_kind_t tray_kind_of(pd_tray_kind_t kind)
{
    switch (kind) {
    case PD_TRAY_AMS:
        return BREATH_TRAY_AMS;
    case PD_TRAY_EXT:
        return BREATH_TRAY_EXT;
    case PD_TRAY_NONE:
    default:
        return BREATH_TRAY_NONE;
    }
}

/** Maps one shared field state to the Breath field state, one to one. */
static breath_field_state_t field_state_of(pd_field_state_t state)
{
    switch (state) {
    case PD_FIELD_FRESH:
        return BREATH_FIELD_FRESH;
    case PD_FIELD_STALE:
        return BREATH_FIELD_STALE;
    case PD_FIELD_MISSING:
        return BREATH_FIELD_MISSING;
    case PD_FIELD_UNCONFIRMED:
    default:
        return BREATH_FIELD_UNCONFIRMED;
    }
}

/** Copies one shared field record into the view record. */
static void copy_field(breath_printer_field_t *out, const pd_printer_field_t *in)
{
    out->state = field_state_of(in->state);
    out->age_s = in->age_s;
}

/** Copies a material string under the output bound, with or without a terminating zero in the source. */
static void copy_material(char *out, size_t out_len, const char *in, size_t in_len)
{
    size_t n = 0; /* Copied length. */

    if (out_len == 0u) {
        return;
    }
    while (n < in_len && in[n] != '\0') {
        n++;
    }
    if (n >= out_len) {
        n = out_len - 1u;
    }
    memcpy(out, in, n);
    out[n] = '\0';
}

void breath_printer_view_init(breath_printer_view_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->tray_ams = -1;
        out->tray_slot = -1;
        out->bed_c = NAN;
        out->bed_target_c = NAN;
        out->nozzle_c = NAN;
        out->nozzle_target_c = NAN;
        out->chamber_c = NAN;
        out->meta = BREATH_META_NONE;
        /* A field without data is missing, never fresh: only a copied snapshot field may report fresh. */
        out->phase.state = BREATH_FIELD_MISSING;
        out->bed.state = BREATH_FIELD_MISSING;
        out->tray.state = BREATH_FIELD_MISSING;
        out->material_field.state = BREATH_FIELD_MISSING;
    }
}

void breath_printer_view_update(breath_printer_view_t *out, const pd_printer_snapshot_t *snapshot,
                                const pd_relay_status_t *relay, int64_t now_us)
{
    bool live; /* Link is live and the last report is under 60 s old. */

    if (out == NULL) {
        return;
    }
    breath_printer_view_init(out);
    if (snapshot == NULL) {
        return;
    }
    live = snapshot->link == PD_LINK_LIVE && snapshot->last_report_us > 0 &&
           now_us >= snapshot->last_report_us && now_us - snapshot->last_report_us < BREATH_PRINTER_LIVE_US;
    out->bound = snapshot->link != PD_LINK_OFF;
    out->live = live;
    out->paused = snapshot->phase == PD_PHASE_PAUSED;
    out->job_active = snapshot->phase == PD_PHASE_PREPARING || snapshot->phase == PD_PHASE_PRINTING;
    /* Contract 2.6: the error flag, a warning, and the Failed phase all authorize the heater interlock (F7). */
    out->error = breath_printer_interlock_error(snapshot->error, snapshot->warning,
                                                snapshot->phase == PD_PHASE_FAILED);
    out->job_gen = snapshot->job_gen;
    memcpy(out->job, snapshot->job, sizeof(out->job));
    out->bed_c = snapshot->bed;
    out->bed_target_c = snapshot->bed_target;
    out->nozzle_c = snapshot->nozzle;
    out->nozzle_target_c = snapshot->nozzle_target;
    out->tray_kind = tray_kind_of(snapshot->tray_kind);
    out->tray_ams = snapshot->tray_ams;
    out->tray_slot = snapshot->tray_slot;
    copy_material(out->material, sizeof(out->material), snapshot->material, sizeof(snapshot->material));
    out->chamber_valid = snapshot->chamber_valid;
    out->chamber_c = snapshot->chamber_c;
    copy_field(&out->phase, &snapshot->phase_field);
    /* The public field describes the latest report. Auto needs the age of the last confirmed measurement. */
    if (snapshot->bed_received_us > 0 && now_us >= snapshot->bed_received_us) {
        int64_t age_s = (now_us - snapshot->bed_received_us) / 1000000 + snapshot->bed_lag_s; /**< Age with relay lag. */
        out->bed.state = age_s < BREATH_PRINTER_STALE_S ? BREATH_FIELD_FRESH : BREATH_FIELD_STALE;
        out->bed.age_s = age_s > UINT32_MAX ? UINT32_MAX : (uint32_t)age_s;
    }
    copy_field(&out->tray, &snapshot->tray_field);
    copy_field(&out->material_field, &snapshot->material_field);
    if (relay != NULL) {
        out->relay_follow = relay->role == PD_RELAY_FOLLOW;
        out->relay_rev_valid = relay->rev_valid;
        out->relay_rev = relay->rev;
        memcpy(out->relay_ip, relay->peer_ip, sizeof(out->relay_ip));
    }
    if (out->relay_follow && (!out->relay_rev_valid || out->relay_rev < 4)) {
        out->meta = BREATH_META_OLD_RELAY;
    } else if (out->tray.state == BREATH_FIELD_UNCONFIRMED ||
               out->material_field.state == BREATH_FIELD_UNCONFIRMED) {
        out->meta = BREATH_META_UNCONFIRMED;
    } else if (out->material[0] != '\0' && out->material_field.state == BREATH_FIELD_FRESH) {
        out->meta = BREATH_META_OK;
    } else {
        out->meta = BREATH_META_UNKNOWN;
    }
}
