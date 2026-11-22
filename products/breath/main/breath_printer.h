/**
 * Adapter from the shared printer owner and relay status to the pure Breath printer view (system contract 5).
 * It copies values under no lock and starts no client: the shared printer modules own the transport.
 * Owner: Breath product, Slice B integration. Contract: system contract 5.1-5.3, amendments R1 and R2, and 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "pd.h"

/** Shared printer include: the snapshot and sharing types of the common printer module. */
#include "pd_printer.h"

/** Fills the view with the unknown, not-bound defaults. */
void breath_printer_view_init(breath_printer_view_t *out);
/**
 * Copies the shared printer snapshot and relay status into the pure view. Field ages come from the snapshot time
 * and now_us. Metadata is BREATH_META_MISSING when this device follows a revision-3 relay.
 */
void breath_printer_view_update(breath_printer_view_t *out, const pd_printer_snapshot_t *snapshot,
                                const pd_relay_status_t *relay, int64_t now_us);
