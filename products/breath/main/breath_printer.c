/**
 * Adapter from the shared printer snapshot to the pure Breath printer view. Slice A copies the shared values that
 * already exist; Slice B adds the AMS, external-spool, chamber, and per-field metadata.
 * Owner: Breath product, Slice B integration. Contract: system contract 5 and 10.2.
 */
#include <math.h>
#include <string.h>

#include "breath_printer.h"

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
    }
}

void breath_printer_view_update(breath_printer_view_t *out, const pd_printer_snapshot_t *snapshot,
                                const pd_relay_status_t *relay, int64_t now_us)
{
    if (out == NULL) {
        return;
    }
    breath_printer_view_init(out);
    if (snapshot == NULL) {
        return;
    }
    out->bound = snapshot->link != PD_LINK_OFF;
    out->live = snapshot->link == PD_LINK_LIVE;
    out->paused = snapshot->phase == PD_PHASE_PAUSED;
    out->job_active = snapshot->phase == PD_PHASE_PREPARING || snapshot->phase == PD_PHASE_PRINTING;
    out->error = snapshot->error;
    out->job_gen = snapshot->job_gen;
    memcpy(out->job, snapshot->job, sizeof(out->job));
    out->bed_c = snapshot->bed;
    out->bed_target_c = snapshot->bed_target;
    out->nozzle_c = snapshot->nozzle;
    out->nozzle_target_c = snapshot->nozzle_target;
    if (relay != NULL) {
        out->relay_follow = relay->role == PD_RELAY_FOLLOW;
        out->relay_rev_valid = relay->rev_valid;
        out->relay_rev = relay->rev;
        memcpy(out->relay_ip, relay->peer_ip, sizeof(out->relay_ip));
    }
    if (out->relay_follow && (!out->relay_rev_valid || out->relay_rev < 4)) {
        out->meta = BREATH_META_OLD_RELAY;
    } else {
        out->meta = BREATH_META_UNKNOWN;
    }
    (void)now_us;
}
