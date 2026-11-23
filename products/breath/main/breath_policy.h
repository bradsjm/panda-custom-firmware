/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure mode, material, and printer policy of the Breath heater (system contract 2). No ESP-IDF type, no clock read,
 * no module pointer: the owner passes copied values and applies the returned decision.
 * Owner: Breath product, Slice C. Contract: system contract 2.1-2.4, 2.6, and 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "breath_types.h"

/** Kind of demand that the policy requests. */
typedef enum {
    BREATH_DEMAND_NONE = 0, /**< No air and no heat. */
    BREATH_DEMAND_FILTER,   /**< Blower only. */
    BREATH_DEMAND_HEAT      /**< Heat is eligible; the thermostat decides the element. */
} breath_demand_t;

/** Job, purge, and drying state that the policy keeps across passes. */
typedef struct {
    bool job_known;            /**< A printer job identity is recorded. */
    uint32_t job_gen;          /**< Job generation that this policy follows. */
    bool job_rearmed;          /**< Auto was re-armed for the current job. */
    bool job_error_block;      /**< A job-specific error block is active. */
    bool purge_armed;          /**< An active job was observed, so purge may start. */
    bool purge_running;        /**< Purge runs. */
    uint64_t purge_end_us;     /**< Absolute purge end. */
    uint64_t dry_start_us;     /**< Absolute drying start. */
    uint64_t dry_end_us;       /**< Absolute drying deadline. */
    bool dry_running;          /**< The drying timer runs. */
    bool filter_demand;        /**< Filter demand latch of the measured-bed trigger. */
    bool heat_demand;          /**< Heater eligibility latch of the measured-bed trigger. */
    breath_material_class_t job_classes[BREATH_MATERIAL_CLASS_COUNT]; /**< Classes observed as active in this job. */
    uint8_t job_class_count;   /**< Number of entries in job_classes. */
    bool job_lock;             /**< A filter-only class was observed in this job: no automatic heat. */
} breath_policy_state_t;

/** One policy decision, with the state that the snapshot renders. */
typedef struct {
    breath_demand_t demand;        /**< Requested demand. */
    int16_t target_c;              /**< Effective target in degrees C; 0 disables heating. */
    breath_target_source_t src;    /**< Source of target_c. */
    breath_material_class_t cls;   /**< Class of the active material; OTHER when none is known. */
    bool cls_valid;                /**< cls is a known material class. */
    int16_t cls_target_c;          /**< Class target in degrees C; 0 when no class is known. */
    breath_op_state_t op;          /**< Suggested operating state. */
    breath_op_reason_t reason;     /**< Reason of op. */
    bool has_inhibit;              /**< inhibit holds a code. */
    breath_inhibit_code_t inhibit; /**< Inhibit that blocks heating. */
    bool purge_started;            /**< A purge transition started this pass. */
    bool purge_ended;              /**< A purge transition ended this pass. */
} breath_policy_out_t;

/**
 * Returns the drying duration in hours of one preset: the PLA or PETG preset hours, or the custom hours for any
 * other preset. This is the only function that maps a dry preset to its duration.
 */
uint8_t breath_dry_hours(const breath_dry_settings_t *dry);
/**
 * Returns the drying target in degrees C of one preset: the PLA or PETG preset target, or the custom target for any
 * other preset. This is the only function that maps a dry preset to its target. A NULL settings record returns 0.
 */
int16_t breath_dry_target_c(const breath_dry_settings_t *dry);
/** Fills the state and the decision with the safe idle defaults. */
void breath_policy_init(breath_policy_state_t *state, breath_policy_out_t *out);
/**
 * Runs one policy pass. It applies the priority order of system contract 2.1 and the material rules of 2.2.
 * Returns the suggested operating state and writes the demand, target, reason, and purge transitions to out.
 * A stub of Slice A returns BREATH_DEMAND_NONE with BREATH_REASON_NONE and records no transitions.
 */
breath_op_state_t breath_policy_step(const breath_settings_t *settings, const breath_printer_view_t *printer,
                                     const breath_sensor_view_t *chamber, breath_mode_t mode, bool enabled,
                                     uint64_t now_us, breath_policy_state_t *state, breath_policy_out_t *out);
/** Resets the job-specific Auto block after an explicit re-arm. */
void breath_policy_rearm(breath_policy_state_t *state);
