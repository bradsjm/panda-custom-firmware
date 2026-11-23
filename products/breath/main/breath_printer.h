/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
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

/**
 * Returns true when the settings bind a Bambu printer: the source is Bambu and a serial, an IP, and an access code
 * are stored, the rule on which the Bambu client connects. This is the only function that decides whether a printer
 * is bound.
 */
bool breath_printer_bound(const pd_settings_t *settings);
/** Fills the view with the unknown, not-bound defaults. */
void breath_printer_view_init(breath_printer_view_t *out);
/**
 * Copies the shared printer snapshot and relay status into the pure view. Field ages come from the snapshot time
 * and now_us. Metadata is BREATH_META_OLD_RELAY when this device follows a relay whose revision is invalid or below
 * 4, BREATH_META_UNCONFIRMED for an unconfirmed tray or material field, BREATH_META_OK for a non-empty fresh
 * material, and BREATH_META_UNKNOWN otherwise.
 */
void breath_printer_view_update(breath_printer_view_t *out, const pd_printer_snapshot_t *snapshot,
                                const pd_relay_status_t *relay, int64_t now_us);
