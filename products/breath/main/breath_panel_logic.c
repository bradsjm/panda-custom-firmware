/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure panel logic of the Breath heater (system contract 4). It debounces the four active-low keys, turns one press
 * into one native request, opens the hotspot on a 5 s Power hold, ignores keys held at boot, and builds the four LED
 * states with the AP, lost-link, and heater-active priorities.
 * Owner: Breath product, Slice C. Contract: system contract 4, amendments U2 and U16, and 10.2.
 */
#include "breath_panel_logic.h"

/** Returns the bit of one key. */
static uint8_t key_bit(breath_key_t key)
{
    return (uint8_t)(1u << (unsigned)key);
}

void breath_panel_init(breath_panel_state_t *state, breath_panel_out_t *out)
{
    if (state != NULL) {
        *state = (breath_panel_state_t){0};
        state->boot_released = false;
    }
    if (out != NULL) {
        *out = (breath_panel_out_t){0};
    }
}

/** Fills one request for a short key action. */
static void short_request(breath_key_t key, bool enabled, breath_request_t *request)
{
    request->cmd = BREATH_CMD_NONE;
    switch (key) {
    case BREATH_KEY_AUTO:
        request->cmd = BREATH_CMD_MODE;
        request->mode = BREATH_MODE_AUTO;
        request->enable = true;
        break;
    case BREATH_KEY_ON:
        request->cmd = BREATH_CMD_MODE;
        request->mode = BREATH_MODE_ON;
        request->enable = true;
        break;
    case BREATH_KEY_DRY:
        request->cmd = BREATH_CMD_MODE;
        request->mode = BREATH_MODE_DRY;
        request->enable = true;
        break;
    case BREATH_KEY_POWER:
    default:
        request->cmd = BREATH_CMD_ENABLE;
        request->enable = !enabled;
        break;
    }
}

void breath_panel_step(breath_panel_state_t *state, uint8_t pressed_mask, bool enabled, uint64_t now_us,
                       breath_panel_out_t *out)
{
    uint8_t changed;  /* Keys whose sampled state differs from the stable mask. */
    uint8_t released; /* Keys whose debounced release starts this pass. */

    if (out == NULL) {
        return;
    }
    *out = (breath_panel_out_t){0};
    if (state == NULL) {
        return;
    }
    /* Ignore a key held at boot until every key is released once. */
    if (!state->boot_released) {
        if (pressed_mask == 0u) {
            state->boot_released = true;
            state->stable_mask = 0u;
            state->candidate_mask = 0u;
        } else {
            state->candidate_mask = pressed_mask;
            return;
        }
    }
    changed = (uint8_t)(pressed_mask ^ state->stable_mask);
    if (changed != 0u) {
        if (state->candidate_mask != pressed_mask) {
            state->candidate_mask = pressed_mask;
            state->candidate_since_us = now_us;
        } else if (now_us - state->candidate_since_us >= BREATH_PANEL_DEBOUNCE_US) {
            released = (uint8_t)(state->stable_mask & (uint8_t)~pressed_mask);
            state->stable_mask = pressed_mask;
            for (unsigned k = 0; k < BREATH_KEY_COUNT; k++) {
                uint8_t bit = key_bit((breath_key_t)k);

                if ((released & bit) != 0u && !state->hold_used[k]) {
                    short_request((breath_key_t)k, enabled, &out->request);
                    out->have_request = true;
                }
                if ((released & bit) != 0u) {
                    state->hold_used[k] = false;
                }
            }
        }
    } else {
        state->candidate_mask = pressed_mask;
    }
    /* The Power hold opens the hotspot once per press and suppresses the short action. */
    if (state->boot_released && (state->stable_mask & key_bit(BREATH_KEY_POWER)) != 0u &&
        !state->hold_used[BREATH_KEY_POWER] && now_us - state->candidate_since_us >= BREATH_PANEL_HOLD_US) {
        state->hold_used[BREATH_KEY_POWER] = true;
        out->hotspot_request = true;
        out->have_request = false;
        out->request.cmd = BREATH_CMD_NONE;
    }
}

void breath_panel_leds(const breath_panel_led_input_t *in, breath_led_state_t leds[BREATH_KEY_COUNT])
{
    if (leds == NULL) {
        return;
    }
    for (unsigned i = 0; i < BREATH_KEY_COUNT; i++) {
        leds[i] = BREATH_LED_OFF;
    }
    if (in == NULL) {
        return;
    }
    /* No output owner or an update in progress: every LED off. */
    if (!in->owner_ok || in->ota_active) {
        return;
    }
    /* The mode LED is solid while enabled; the operator off state lights no mode LED. */
    if (in->enabled && in->mode != BREATH_MODE_OFF) {
        if (in->mode == BREATH_MODE_AUTO) {
            leds[BREATH_KEY_AUTO] = BREATH_LED_ON;
        } else if (in->mode == BREATH_MODE_ON) {
            leds[BREATH_KEY_ON] = BREATH_LED_ON;
        } else if (in->mode == BREATH_MODE_DRY) {
            leds[BREATH_KEY_DRY] = BREATH_LED_ON;
        }
    }
    /* Hotspot: the Dry LED blinks in every mode and while off. */
    if (in->hotspot_on) {
        leds[BREATH_KEY_DRY] = BREATH_LED_BLINK1;
    }
    /* A bound printer that is not live blinks the Auto LED and clears the other mode LEDs while enabled. */
    if (in->enabled && in->printer_problem) {
        leds[BREATH_KEY_AUTO] = BREATH_LED_BLINK1;
        leds[BREATH_KEY_ON] = BREATH_LED_OFF;
        leds[BREATH_KEY_DRY] = BREATH_LED_OFF;
    }
    /* A heater blink wins over the Power solid; a blower without heat lights Power solid. */
    if (in->heater_on) {
        leds[BREATH_KEY_POWER] = BREATH_LED_BLINK2;
    } else if (in->blower_on) {
        leds[BREATH_KEY_POWER] = BREATH_LED_ON;
    }
}
