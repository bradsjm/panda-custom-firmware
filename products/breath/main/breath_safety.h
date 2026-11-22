/**
 * Pure safety detectors and fault decisions of the Breath heater (system contract 3). It receives values and returns
 * one decision: inhibit code, latch, heat permission, and safety airflow. No ESP-IDF type, no clock read.
 * Owner: Breath product, Slice C. Contract: system contract 3.1-3.4 and 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "breath_types.h"

/** Detector evidence of one pass. Only the fields that the detector computed are valid. */
typedef struct {
    bool chamber_rise_valid; /**< chamber_rise_c holds a value. */
    double chamber_rise_c;   /**< Chamber rise of the not-warming window. */
    bool element_rise_valid; /**< element_rise_c holds a value. */
    double element_rise_c;   /**< Element rise of the failed-heater test. */
    uint64_t heater_on_us;   /**< Actual heater-on time in the current test. */
    bool welded_valid;       /**< welded_rise_c holds a value. */
    double welded_rise_c;    /**< Element rise while the heater was commanded off. */
    double welded_delta_c;   /**< Increase of element minus chamber. */
    bool not_warming;        /**< The not-warming window tripped. */
    bool failed_heater;      /**< The failed-heater test tripped. */
    bool welded;             /**< The welded-relay detector tripped. */
} breath_safety_evidence_t;

/** Detector state that survives between passes. */
typedef struct {
    bool latched;                 /**< A fault is latched. */
    breath_fault_code_t fault;    /**< Latched fault. */
    breath_inhibit_code_t inhibit;/**< Current inhibit. */
    uint64_t heater_off_us;       /**< Last heater-off transition. */
    uint64_t on_since_us;         /**< Start of the current heater-on period, 0 when off. */
    uint64_t accumulated_on_us;   /**< Accumulated heater-on time of the failed-heater test. */
    double element_start_c;       /**< Element temperature at the start of the failed-heater test. */
    uint64_t cool_since_us;       /**< Start of the cool window for fault clear, 0 when not cooling. */
} breath_safety_state_t;

/** One safety decision. */
typedef struct {
    bool inhibit;                 /**< An inhibit blocks heating. */
    breath_inhibit_code_t inhibit_code; /**< First inhibit code. */
    bool heat_allowed;            /**< Heating is admitted now. */
    bool blower_required;         /**< Cool airflow is required. */
    bool latch_new;               /**< A new fault was latched this pass. */
    breath_fault_code_t fault;    /**< Latched fault, BREATH_FAULT_CODE_NONE when none. */
    breath_safety_evidence_t evidence; /**< Detector evidence for the fault record. */
} breath_safety_out_t;

/** Fills the state and the decision with the safe refused result: inhibit not_ready, no heat. */
void breath_safety_init(breath_safety_state_t *state, breath_safety_out_t *out);
/**
 * Runs one safety pass over the copied sensor, printer, and output values. A latched fault always refuses heat.
 * A stub of Slice A keeps BREATH_INHIBIT_CODE_NOT_READY and heat_allowed false.
 */
void breath_safety_step(breath_safety_state_t *state, const breath_sensor_view_t *chamber,
                        const breath_sensor_view_t *element, const breath_printer_view_t *printer,
                        bool heater_commanded, bool blower_commanded, uint64_t now_us, breath_safety_out_t *out);
/** Returns true when the fault-clear preconditions of system contract 3.4 hold now. */
bool breath_safety_clear_ready(const breath_safety_state_t *state, const breath_sensor_view_t *chamber,
                               const breath_sensor_view_t *element, uint64_t now_us);
/** Clears the latch. The caller commits the cleared record first and then reopens admission. */
void breath_safety_clear(breath_safety_state_t *state);
