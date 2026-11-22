/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure panel logic of the Breath heater (system contract 4). It debounces the four active-low keys, turns one press
 * into one native request, opens the hotspot on a 5 s Power hold, ignores keys held at boot, and builds the four-bit
 * LED mask with the AP, lost-link, and heater-active priorities.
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
        out->led_mask = 0;
        for (uint8_t i = 0; i < BREATH_KEY_COUNT; i++) {
            out->leds[i] = BREATH_LED_OFF;
        }
    }
}

/** Fills one request for a short key action. */
static void short_request(breath_key_t key, bool enabled, breath_request_t *request)
{
    request->kind = BREATH_REQUEST_NONE;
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

/** Builds the LED states from the mask and its blink bits. */
static void decode_leds(uint8_t mask, uint8_t blink, breath_panel_out_t *out)
{
    for (unsigned i = 0; i < BREATH_KEY_COUNT; i++) {
        uint8_t bit = (uint8_t)(1u << i);

        if ((mask & bit) == 0u) {
            out->leds[i] = BREATH_LED_OFF;
        } else if ((blink & bit) != 0u) {
            out->leds[i] = BREATH_LED_BLINK1;
        } else {
            out->leds[i] = BREATH_LED_ON;
        }
    }
}

void breath_panel_step(breath_panel_state_t *state, const breath_panel_input_t *in, breath_mode_t mode,
                       bool enabled, uint64_t now_us, breath_panel_out_t *out)
{
    uint8_t changed; /* Keys whose sampled state differs from the stable mask. */
    uint8_t released; /* Keys whose debounced release starts this pass. */
    uint8_t mask = 0; /* Applied LED mask. */
    uint8_t blink = 0; /* Applied blink mask. */

    if (out == NULL) {
        return;
    }
    *out = (breath_panel_out_t){0};
    out->request.kind = BREATH_REQUEST_NONE;
    if (state == NULL || in == NULL) {
        decode_leds(0, 0, out);
        return;
    }
    /* Ignore a key held at boot until every key is released once. */
    if (!state->boot_released) {
        if (in->pressed_mask == 0u) {
            state->boot_released = true;
            state->stable_mask = 0u;
            state->candidate_mask = 0u;
        } else {
            state->candidate_mask = in->pressed_mask;
            decode_leds(0, 0, out);
            return;
        }
    }
    changed = (uint8_t)(in->pressed_mask ^ state->stable_mask);
    if (changed != 0u) {
        if (state->candidate_mask != in->pressed_mask) {
            state->candidate_mask = in->pressed_mask;
            state->candidate_since_us = now_us;
        } else if (now_us - state->candidate_since_us >= BREATH_PANEL_DEBOUNCE_US) {
            released = (uint8_t)(state->stable_mask & (uint8_t)~in->pressed_mask);
            state->stable_mask = in->pressed_mask;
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
        state->candidate_mask = in->pressed_mask;
    }
    /* The Power hold opens the hotspot once per press and suppresses the short action. */
    if (state->boot_released && (state->stable_mask & key_bit(BREATH_KEY_POWER)) != 0u &&
        !state->hold_used[BREATH_KEY_POWER] && now_us - state->candidate_since_us >= BREATH_PANEL_HOLD_US) {
        state->hold_used[BREATH_KEY_POWER] = true;
        out->hotspot_request = true;
        out->have_request = false;
        out->request.cmd = BREATH_CMD_NONE;
        out->request.kind = BREATH_REQUEST_NONE;
    }

    if (!in->owner_ok || in->ota_active) {
        decode_leds(0, 0, out);
        out->led_mask = 0;
        return;
    }
    if (mode != BREATH_MODE_OFF && enabled) {
        if (mode == BREATH_MODE_AUTO) {
            mask |= key_bit(BREATH_KEY_AUTO);
        } else if (mode == BREATH_MODE_ON) {
            mask |= key_bit(BREATH_KEY_ON);
        } else if (mode == BREATH_MODE_DRY) {
            mask |= key_bit(BREATH_KEY_DRY);
        }
    }
    /* AP blink overrides the Dry solid, including during operator off. */
    if (in->hotspot_on) {
        mask &= (uint8_t)~key_bit(BREATH_KEY_DRY);
        mask |= key_bit(BREATH_KEY_DRY);
        blink |= key_bit(BREATH_KEY_DRY);
    }
    /* Lost-link blink overrides the mode indication, suppressed during operator off. */
    if (enabled && in->printer_problem) {
        mask &= (uint8_t)~(key_bit(BREATH_KEY_AUTO) | key_bit(BREATH_KEY_ON) | key_bit(BREATH_KEY_DRY));
        mask |= key_bit(BREATH_KEY_AUTO);
        blink |= key_bit(BREATH_KEY_AUTO);
        blink &= (uint8_t)~key_bit(BREATH_KEY_DRY);
    }
    /* Heater-active blink overrides the Power solid. */
    if (in->heater_on) {
        mask |= key_bit(BREATH_KEY_POWER);
        blink |= key_bit(BREATH_KEY_POWER);
    } else if (in->blower_on) {
        mask |= key_bit(BREATH_KEY_POWER);
        blink &= (uint8_t)~key_bit(BREATH_KEY_POWER);
    }
    out->led_mask = mask;
    out->leds[BREATH_KEY_AUTO] = (mask & key_bit(BREATH_KEY_AUTO)) != 0u
                                     ? ((blink & key_bit(BREATH_KEY_AUTO)) != 0u ? BREATH_LED_BLINK1 : BREATH_LED_ON)
                                     : BREATH_LED_OFF;
    out->leds[BREATH_KEY_ON] = (mask & key_bit(BREATH_KEY_ON)) != 0u
                                   ? ((blink & key_bit(BREATH_KEY_ON)) != 0u ? BREATH_LED_BLINK1 : BREATH_LED_ON)
                                   : BREATH_LED_OFF;
    out->leds[BREATH_KEY_DRY] = (mask & key_bit(BREATH_KEY_DRY)) != 0u
                                    ? ((blink & key_bit(BREATH_KEY_DRY)) != 0u ? BREATH_LED_BLINK1 : BREATH_LED_ON)
                                    : BREATH_LED_OFF;
    out->leds[BREATH_KEY_POWER] = (mask & key_bit(BREATH_KEY_POWER)) != 0u
                                      ? ((blink & key_bit(BREATH_KEY_POWER)) != 0u ? BREATH_LED_BLINK2 : BREATH_LED_ON)
                                      : BREATH_LED_OFF;
}
