/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure record codecs, filter accounting rules, and the save rule of the operating state of the Breath heater (system
 * contract 7.2). It encodes fields explicitly, never a padded C struct, and never writes flash. It defines two
 * records: the filter usage and the operating state (mode, on or off, drying time). The fault list is a RAM-only view
 * of the current boot. The synchronous NVS adapter lives in breath_store.c.
 * Owner: Breath product, Slice D. Contract: system contract 7.2 and 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "breath_types.h"

/** Schema version of the filter record. */
#define BREATH_RECORD_VERSION 1
/** Largest encoded filter record in bytes. */
#define BREATH_RECORD_FILTER_MAX 64
/** Shortest accepted gap between two routine filter commits, in seconds. */
#define BREATH_FILTER_COMMIT_MIN_S 900

/** Persisted filter usage. */
typedef struct {
    uint8_t version;        /**< Record version. */
    uint32_t generation;    /**< Commit generation. */
    uint64_t lifetime_s;    /**< Blower lifetime in seconds. */
    uint64_t baseline_s;    /**< Replacement baseline in seconds. */
    uint64_t used_s;        /**< Derived: lifetime minus baseline, clamped at zero. */
} breath_filter_record_t;

/** RAM-only fault list of the current boot. Nothing in this struct is written to flash. */
typedef struct {
    uint8_t version;        /**< Record version. */
    uint32_t sequence;      /**< Newest fault sequence. */
    uint8_t count;          /**< Number of entries in entries. */
    breath_fault_entry_t entries[BREATH_FAULT_HISTORY_MAX]; /**< Newest first. */
} breath_faults_record_t;

/** Result of one decode. */
typedef enum {
    BREATH_DECODE_OK = 0,      /**< Record valid. */
    BREATH_DECODE_ABSENT,      /**< No record stored. */
    BREATH_DECODE_BAD_LENGTH,  /**< Length mismatch. */
    BREATH_DECODE_BAD_VERSION, /**< Unknown schema version. */
    BREATH_DECODE_BAD_CHECKSUM,/**< Checksum mismatch. */
    BREATH_DECODE_BAD_VALUE    /**< A field is outside its range. */
} breath_decode_t;

/** Schema version of the operating-state record. */
#define BREATH_STATE_RECORD_VERSION 1
/** Largest encoded operating-state record in bytes. */
#define BREATH_RECORD_STATE_MAX 32
/** Shortest gap between two saves of the drying time left, in seconds. */
#define BREATH_STATE_DRY_SAVE_S 600

/**
 * Operating state that a restart keeps: the selected mode, the on or off state, and a running drying timer. Faults,
 * holds, the purge, and the cooldown are not part of it.
 */
typedef struct {
    breath_mode_t selected; /**< Selected mode: BREATH_MODE_AUTO, BREATH_MODE_ON, or BREATH_MODE_DRY. */
    bool enabled;           /**< The unit is on. False is Off. */
    bool dry_running;       /**< The drying timer runs. Only with Dry selected and the unit on. */
    uint32_t dry_left_s;    /**< Drying seconds left, 1 to dry_total_s while the timer runs, else 0. */
    uint32_t dry_total_s;   /**< Drying duration in seconds, at most 99 h while the timer runs, else 0. */
} breath_state_record_t;

/** Encodes the operating-state record into buf. Returns the length, or 0 when cap is too small. */
size_t breath_state_encode(const breath_state_record_t *record, uint8_t *buf, size_t cap);
/** Decodes the operating-state record. A field outside its range or a combination the owner cannot reach is BAD_VALUE. */
breath_decode_t breath_state_decode(const uint8_t *buf, size_t len, breath_state_record_t *record);
/**
 * Returns true when the owner must save the operating state at now_s. A change of the mode, the on or off state, the
 * drying flag, or the drying duration is due at once. A running drying timer is due again BREATH_STATE_DRY_SAVE_S after the last attempt, so a
 * power loss repeats at most that much drying. Nothing is due while an update runs: the update stop is not an operator
 * change, and the restart after the update restores the state from before it.
 */
bool breath_state_save_due(const breath_state_record_t *saved, const breath_state_record_t *current, bool ota_active,
                           uint64_t now_s, uint64_t last_attempt_s);

/** Encodes the filter record into buf. Returns the length, or 0 when cap is too small. */
size_t breath_filter_encode(const breath_filter_record_t *record, uint8_t *buf, size_t cap);
/** Decodes the filter record. */
breath_decode_t breath_filter_decode(const uint8_t *buf, size_t len, breath_filter_record_t *record);
/** Returns true when another routine filter commit is due at now_s. */
bool breath_filter_commit_due(uint64_t now_s, uint64_t last_commit_s);

/** Outcome of the boot load of the filter record. */
typedef enum {
    BREATH_FILTER_LOAD_OK = 0,   /**< A valid record was loaded: usage is known. */
    BREATH_FILTER_LOAD_MISSING,  /**< The key is absent: usage is zero. */
    BREATH_FILTER_LOAD_UNREADABLE/**< Any other read or decode error: usage is unknown. */
} breath_filter_load_t;

/**
 * Owner RAM state of the filter counter. A load error keeps used_valid false, so the published usage stays null
 * until an explicit reset installs a baseline.
 */
typedef struct {
    breath_filter_record_t record; /**< Current record under construction. */
    bool used_valid;               /**< Usage is known: the load succeeded or a reset installed a baseline. */
    bool persist_ok;               /**< The latest load or save succeeded. */
    bool dirty;                    /**< Usage changed and is not committed. */
    uint64_t last_attempt_s;       /**< Time of the latest checkpoint attempt in whole seconds. */
} breath_filter_tracker_t;

/** Initializes the tracker from the boot load outcome. A missing key is zero usage; any error is unknown usage. */
void breath_filter_tracker_init(breath_filter_tracker_t *tracker, breath_filter_load_t status,
                                const breath_filter_record_t *record);
/**
 * Accounts the elapsed blower run time. The dirty flag changes only when usage is known; an unreadable record stays
 * unreadable until BREATH_CMD_FILTER_RESET commits a new baseline.
 */
void breath_filter_tracker_account(breath_filter_tracker_t *tracker, bool blower_on, uint32_t seconds);
/**
 * Returns true when a routine checkpoint must run: usage is known and dirty, the blower and the heater are off, the
 * postrun is finished, and BREATH_FILTER_COMMIT_MIN_S passed since the last attempt. The enabled state does not
 * matter, because a unit in Auto stays enabled between prints. It also records the attempt time, so a failed save waits another
 * interval.
 */
bool breath_filter_checkpoint_due(breath_filter_tracker_t *tracker, bool blower_on, bool heater_on,
                                  bool postrun_active, uint64_t now_s);
/** Reports one checkpoint outcome. Success clears the dirty flag; a failure keeps it and clears persist_ok. */
void breath_filter_checkpoint_done(breath_filter_tracker_t *tracker, bool ok);
/**
 * Builds the record of an explicit reset when the outputs are idle: blower and heater off and no postrun. The record
 * keeps the measured lifetime, makes it the new baseline, clears used seconds, and increments the generation.
 * Returns false when an output runs.
 */
bool breath_filter_reset_record(const breath_filter_tracker_t *tracker, bool blower_on, bool heater_on,
                                bool postrun_active, breath_filter_record_t *record);
/**
 * Reports one reset outcome at now_s. Only a successful save installs the new baseline and makes usage known. Both
 * outcomes move the attempt clock, so a routine checkpoint waits another interval after an explicit reset.
 */
void breath_filter_reset_done(breath_filter_tracker_t *tracker, const breath_filter_record_t *record, bool ok,
                              uint64_t now_s);

/** Result of one explicit filter reset. */
typedef enum {
    BREATH_FILTER_RESET_OK = 0,      /**< The record was saved, then the new baseline was installed. */
    BREATH_FILTER_RESET_BUSY,        /**< An output runs: nothing was saved and the tracker is unchanged. */
    BREATH_FILTER_RESET_SAVE_FAILED, /**< The save failed: the old baseline stays and persist_ok is false. */
} breath_filter_reset_result_t;

/** Saves one filter record durably. Returns true only when the record is committed. */
typedef bool (*breath_filter_save_fn)(const breath_filter_record_t *record, void *ctx);

/**
 * Runs one explicit filter reset at now_s: builds the reset record while the outputs are idle, saves it through save,
 * and only then reports the outcome to the tracker. A failed save keeps the old baseline, so the reported usage never
 * runs ahead of the stored record. Owner task only.
 */
breath_filter_reset_result_t breath_filter_reset(breath_filter_tracker_t *tracker, bool blower_on, bool heater_on,
                                                 bool postrun_active, uint64_t now_s, breath_filter_save_fn save,
                                                 void *ctx);
