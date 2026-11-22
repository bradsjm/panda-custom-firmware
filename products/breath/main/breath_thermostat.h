/**
 * Pure thermostat and chamber trend of the Breath heater (system contract 2.5). No ESP-IDF type, no clock read.
 * Owner: Breath product, Slice C. Contract: system contract 2.5, 3, table "Element foldback", and 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "breath_types.h"

/** One-second chamber mean used by the slope. */
typedef struct {
    bool valid;      /**< The mean holds a value. */
    double c;        /**< Chamber temperature in degrees C. */
} breath_thermostat_mean_t;

/** Thermostat state that survives between passes. */
typedef struct {
    bool heat_on;                        /**< Current heat request. */
    uint64_t last_off_us;                /**< Last heater-off transition. */
    uint64_t last_eval_us;               /**< Last evaluation time. */
    uint64_t last_mean_us;               /**< Time of the last accepted one-second mean. */
    double mean_sum_c;                   /**< Sum of the samples of the current mean. */
    uint32_t mean_count;                 /**< Samples in the current mean. */
    breath_thermostat_mean_t means[BREATH_THERMOSTAT_SLOPE_POINTS]; /**< Newest first rolling means. */
    uint8_t mean_head;                   /**< Index of the newest mean. */
} breath_thermostat_state_t;

/** Result of one thermostat evaluation. */
typedef struct {
    bool heat_request;   /**< Request heater on. */
    bool foldback;       /**< Element limit suspends heating. */
    bool at_target;      /**< Predicted chamber temperature reached the target. */
    bool have_slope;     /**< slope_c_s holds a value. */
    double slope_c_s;    /**< Chamber slope in degrees C per second. */
    bool have_predicted; /**< predicted_c holds a value. */
    double predicted_c;  /**< Predicted chamber temperature in degrees C. */
} breath_thermostat_out_t;

/** Fills the state and the result with the safe no-heat defaults. */
void breath_thermostat_init(breath_thermostat_state_t *state, breath_thermostat_out_t *out);
/**
 * Evaluates regulation at BREATH_THERMOSTAT_PERIOD_US. Heat is requested below target minus 2 C and released when the
 * 8 s prediction reaches the target, with a 2 s minimum off interval. Element foldback wins over every request.
 * A stub of Slice A returns no heat request and no foldback.
 */
void breath_thermostat_step(breath_thermostat_state_t *state, int16_t target_c, bool demand_heat,
                            const breath_sensor_view_t *chamber, const breath_sensor_view_t *element,
                            uint64_t now_us, breath_thermostat_out_t *out);
