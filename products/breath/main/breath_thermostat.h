/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure on/off thermostat of the Breath heater (system contract 2.5). No ESP-IDF type, no clock read, no module
 * pointer. The bonded thermal cutoff and the self-limiting PTC cover the element; this unit only regulates the
 * chamber with a 2 C band and a 2 s dwell.
 * Owner: Breath product, Slice C. Contract: system contract 2.5 and 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "breath_types.h"

/** Thermostat state that survives between passes. */
typedef struct {
    bool heat_on;        /**< Current heat request. */
    uint64_t last_off_us;/**< Last heater-off transition, 0 before the first. */
} breath_thermostat_state_t;

/** Result of one thermostat evaluation. */
typedef struct {
    bool heat_request;   /**< Request heater on. */
} breath_thermostat_out_t;

/** Fills the state and the result with the safe no-heat defaults. */
void breath_thermostat_init(breath_thermostat_state_t *state, breath_thermostat_out_t *out);
/** Records an actual heater-off transition at now_us and clears the heat request. */
void breath_thermostat_stop(breath_thermostat_state_t *state, uint64_t now_us);
/**
 * Runs one regulation pass. Heat is released when the chamber reaches the target and requested again only when the
 * chamber is at least 2 C below the target and the heater has been off for 2 s. A missing demand, a zero target, or
 * an invalid or stale chamber releases heat without waiting for the 2 s dwell. The element is not evaluated.
 */
void breath_thermostat_step(breath_thermostat_state_t *state, int16_t target_c, bool demand_heat,
                            const breath_sensor_view_t *chamber, uint64_t now_us, breath_thermostat_out_t *out);
