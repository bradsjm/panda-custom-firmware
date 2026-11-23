/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure panel debounce, gestures, and LED indication of the Breath heater (system contract 4). No GPIO access, no
 * task, no clock read: the owner passes sampled levels, the copied state, and a monotonic time. The LED states here
 * are the single source of the applied LEDs and of the native state indication.
 * Owner: Breath product, Slice C. Contract: system contract 4, amendments U2 and U16, and 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "breath_types.h"

/** Debounce of one button in microseconds. */
#define BREATH_PANEL_DEBOUNCE_US 40000
/** Power-button hold that opens the hotspot, in microseconds. */
#define BREATH_PANEL_HOLD_US 5000000

/** One panel button. */
typedef enum {
    BREATH_KEY_AUTO = 0, /**< Auto key, GPIO6 LED. */
    BREATH_KEY_ON,       /**< On key, GPIO5 LED. */
    BREATH_KEY_DRY,      /**< Dry key, GPIO4 LED. */
    BREATH_KEY_POWER,    /**< Power key, GPIO21 LED. */
    BREATH_KEY_COUNT     /**< Number of keys, in the frozen left-to-right order. */
} breath_key_t;

/**
 * Inputs of one LED pass. The owner copies the operating state and the applied output levels, so the pure rule never
 * reads the owner state, the network, or a GPIO.
 */
typedef struct {
    breath_mode_t mode;   /**< Selected operating mode. */
    bool enabled;         /**< The operator enabled state. */
    bool ota_active;      /**< OTA admission is closed. */
    bool printer_problem; /**< A bound printer link is unhealthy. */
    bool hotspot_on;      /**< The hotspot runs: the Dry LED blinks. */
    bool heater_on;       /**< The heater output is actually commanded on. */
    bool blower_on;       /**< The blower output is actually commanded on. */
    bool owner_ok;        /**< The output owner and its deadline timer run. */
} breath_panel_led_input_t;

/** Panel state that survives between passes. */
typedef struct {
    uint8_t stable_mask;               /**< Debounced pressed mask. */
    uint8_t candidate_mask;            /**< Candidate mask of the current debounce window. */
    uint64_t candidate_since_us;       /**< Start of the candidate window. */
    bool hold_used[BREATH_KEY_COUNT];  /**< A long press was recognized for this press. */
    bool boot_released;                /**< The boot-held keys were released. */
} breath_panel_state_t;

/** Result of one panel pass. */
typedef struct {
    bool have_request;   /**< request holds a native command. */
    breath_request_t request; /**< Request to submit to the owner. */
    bool hotspot_request;/**< The Power hold asks for the hotspot once per press. */
} breath_panel_out_t;

/** Fills the state and the result with the boot-safe defaults: all LEDs off, no request. */
void breath_panel_init(breath_panel_state_t *state, breath_panel_out_t *out);
/**
 * Runs one key pass over the debounced pressed mask. A debounced short press yields one request and one action. The
 * Power hold yields the hotspot request once and suppresses its short action.
 */
void breath_panel_step(breath_panel_state_t *state, uint8_t pressed_mask, bool enabled, uint64_t now_us,
                       breath_panel_out_t *out);
/**
 * Builds the four LED states from the operating state and the applied output levels. Every LED is off when the owner
 * is not ready or OTA is active, the mode LED is solid while enabled, the hotspot blinks the Dry LED in every mode,
 * a bound printer that is not live blinks the Auto LED and clears the other mode LEDs, a heater blink wins over the
 * Power solid, and a blower without heat lights Power solid. A NULL input gives all LEDs off.
 */
void breath_panel_leds(const breath_panel_led_input_t *in, breath_led_state_t leds[BREATH_KEY_COUNT]);
