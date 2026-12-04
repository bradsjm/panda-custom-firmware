/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Internal header of the printer module (pd_printer.c, pd_bambu.c, pd_bambu_parse.c, pd_ssdp.c, pd_relay.c).
 *
 * Part 1 is pure C: it needs only pd.h types and json_parser, so host tests can compile it.
 * Part 2 lists the glue functions that the printer files use to talk to each other.
 * Other modules must not include this file. Use pd.h.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pd.h"

/* ------------------------------------------------------------------------------------------
 * Part 1: pure parsing (pd_bambu_parse.c)
 * ---------------------------------------------------------------------------------------- */

/** Largest report document accepted, in bytes. A bigger document is rejected as a whole. */
#define PD_BP_MAX_DOC 32768
/**
 * Most JSON tokens one report may have. The parser counts the tokens first and rejects a report
 * above this cap, then allocates exactly the counted number, at most 2048 * 20 B = 40 KiB.
 */
#define PD_BP_MAX_TOKENS 2048
/** Seconds without a valid report after which a live link becomes stale. */
#define PD_STALE_S 60

/** Result of merging one Bambu report document. */
typedef enum {
    PD_BP_MERGED = 0, /**< The document held a status `print` object and was merged. */
    PD_BP_IGNORED,    /**< Valid JSON without a status `print` object, for example an ack. */
    PD_BP_REJECTED,   /**< Oversized, malformed, or out of memory. Nothing changed. */
} pd_bp_result_t;

/** One cached AMS tray material (system contract 5.2). */
typedef struct {
    bool present;                    /**< A valid tray_type was merged for this unit and slot. */
    char material[PD_MATERIAL_LEN];  /**< Material string, empty when the tray is empty or unknown. */
} pd_bp_tray_cache_t;

/** Merge state for the Bambu report stream. The snapshot is embedded. */
typedef struct {
    pd_printer_snapshot_t snap; /**< Merged printer snapshot. */
    char gcode_file[80];        /**< Last gcode_file value, to detect a new job. */
    char subtask[80];           /**< Last subtask_name value, to detect a new job. */
    bool hms_error;             /**< An HMS entry with severity fatal or serious is present. */
    bool hms_warning;           /**< An HMS entry with common or unknown severity is present. */
    bool phase_fresh;           /**< The phase is trusted: a valid gcode_state in this session, a kept phase, or a live relay's snapshot. */
    bool gcode_running;         /**< The last gcode_state was RUNNING, so layer_num refines the phase. */
    pd_bp_tray_cache_t trays[16][4]; /**< AMS material cache: 16 units by 4 slots, retained across deltas. */
    bool ext_present;           /**< The external spool record has a valid material string. */
    char ext_material[PD_MATERIAL_LEN]; /**< External spool material from print.vt_tray.tray_type. */
} pd_bp_state_t;

/** Fills a merge state with the "nothing known" snapshot. Keeps source and job_gen as zero. */
void pd_bp_reset(pd_bp_state_t *st);
/**
 * Merges one report document into the state using the merge rules in pd_printer.h.
 * On PD_BP_MERGED, *changed tells whether any snapshot field changed. The state is not
 * touched on any other result. The caller sets link and last_report_us.
 */
pd_bp_result_t pd_bp_merge(pd_bp_state_t *st, const char *json, size_t len, bool *changed);
/**
 * Marks the start of a new MQTT session. The snapshot keeps its last-known values. The phase stays
 * fresh only when it is already trusted (a gcode_state in this device's session, or a live relay's
 * snapshot) and the last report is younger than PD_STALE_S at now_us. A takeover or a short reconnect
 * then goes live on the first report instead of waiting for a pushall. Otherwise the phase counts as
 * stale until the session reports a valid gcode_state.
 */
void pd_bp_session_start(pd_bp_state_t *st, int64_t now_us);
/**
 * Returns the link after a merged report: LIVE once the session has a fresh phase, else `cur`
 * unchanged, so a delta without a phase cannot make old data live and a waiting link stays waiting.
 */
pd_link_t pd_bp_link_after_report(const pd_bp_state_t *st, pd_link_t cur);
/** Maps a gcode_state string to a phase. Unknown tokens map to PD_PHASE_UNKNOWN. */
pd_phase_t pd_bp_phase_from_gcode_state(const char *s);
/** Returns true when moving from phase `from` to phase `to` starts a new job. */
bool pd_bp_phase_starts_job(pd_phase_t from, pd_phase_t to);

/** One validated Home Assistant printer input document. */
typedef struct {
    bool online;        /**< The upstream printer is available. */
    pd_phase_t phase;   /**< Normalized phase. */
    int progress;       /**< 0..100, or -1 when null or absent. */
    int remaining_min;  /**< Minutes, or -1 when null or absent. */
    int stage;          /**< Stage code, or -1 when null or absent. */
    bool error;         /**< Error flag. */
    bool warning;       /**< Warning flag. */
} pd_ha_input_t;

/** Validates a HA printer input document strictly (API.md). Returns false when invalid. */
bool pd_bp_parse_ha_input(const char *json, size_t len, pd_ha_input_t *out);
/** Writes a HA input into the state snapshot. Returns true when the snapshot changed. */
bool pd_bp_apply_ha(pd_bp_state_t *st, const pd_ha_input_t *in);
/**
 * Writes a follower snapshot from another Panda device into the state. Increments job_gen when
 * new_job is set. Source, link, last_report_us, and the session freshness stay untouched.
 * Returns true when any field changed.
 */
bool pd_bp_apply_peer(pd_bp_state_t *st, const pd_printer_snapshot_t *in, bool new_job);

/**
 * Parses one SSDP datagram (NOTIFY or a search response) from a Bambu printer. Headers are
 * case-insensitive: Location, USN, DevModel.bambu.com, DevName.bambu.com. Returns true only
 * when the datagram has a valid serial and IPv4 address. A byebye notice returns false.
 */
bool pd_bp_ssdp_parse(const char *msg, size_t len, pd_found_printer_t *out);

/* ------------------------------------------------------------------------------------------
 * Part 2: glue between the printer files (target only)
 * ---------------------------------------------------------------------------------------- */

/** Returns the current connection epoch. A session passes it back so stale callbacks are dropped. */
uint32_t pd_printer_bambu_epoch(void);
/**
 * Feeds one reassembled Bambu report into the snapshot. Returns true when the report was valid
 * and the session has a fresh phase, so the link is live. A valid report without a phase merges
 * but returns false. Drops the report when the epoch is old or the source is not Bambu.
 */
bool pd_printer_bambu_feed(uint32_t epoch, const char *json, size_t len);
/** Sets the link status from the Bambu session. Ignored when the epoch is old. */
void pd_printer_bambu_link(uint32_t epoch, pd_link_t link);
/** Allows (true) or stops (false) the direct Bambu connection. Called by the relay task on a role change. Non-blocking. */
void pd_printer_relay_direct(bool direct);
/**
 * Applies a follower snapshot for `serial` from another Panda device. Ignored unless the source is
 * Bambu, this device is not direct, and serial is still the bound serial.
 */
void pd_printer_relay_input(const char *serial, const pd_printer_snapshot_t *in, bool new_job);
/**
 * Starts a new MQTT session for the epoch: the phase counts as stale until the session reports a
 * valid gcode_state, and the link becomes CONNECTING (a stale link stays stale). The session sets
 * WAITING when its report subscription succeeds. Ignored when the epoch is old.
 */
void pd_printer_bambu_session_start(uint32_t epoch);

/** Creates the Bambu client task. Call once. */
esp_err_t pd_bambu_start(void);
/**
 * Hands the wanted Bambu connection to the client task. Non-blocking. A changed target restarts
 * the session. With retry set, an auth-failed latch is cleared so the client tries again.
 */
void pd_bambu_apply(bool enabled, const char *ip, const char *serial, const char *code, bool retry);
/** Drops the current session and reconnects at once. Used for a stale link. Non-blocking. */
void pd_bambu_reconnect(void);
/** Requests a pushall if the session is up and the 5 min rule allows it. */
esp_err_t pd_bambu_request_full(void);
/** Seconds until the next pushall is allowed for the current IP, 0 when allowed now. */
uint32_t pd_bambu_full_wait_s(void);
