/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure indicator logic. See pwr_indicator_logic.h.
 * Owner: PWR logic.
 */
#include "pwr_indicator_logic.h"

/** Channel order on the wire, as indexes into {red, green, blue}: green, red, blue. The WS2812 default; not decoded from stock for this part. */
static const uint8_t k_order[3] = {1, 0, 2};
/** Channel value of the white pattern, so that three lit channels draw about as much as one. */
#define IND_WHITE (PWR_IND_LEVEL * 6 / 10)
/** Green channel value of the amber pattern. */
#define IND_AMBER_G (PWR_IND_LEVEL * 45 / 100)
/** Period of the bind blink in milliseconds, half of it on. */
#define IND_BIND_PERIOD_MS 500u
/** Period of the alert blink in milliseconds, half of it on. */
#define IND_ALERT_PERIOD_MS 1000u
/** Period of the hotspot blink in milliseconds, half of it on. */
#define IND_HOTSPOT_PERIOD_MS 2000u
/** Period of the OTA pulse in milliseconds: a triangle from dark to the full level and back. */
#define IND_OTA_PERIOD_MS 1500u

/** Returns true in the first half of a period. */
static bool on_phase(uint32_t now_ms, uint32_t period_ms)
{
    return (now_ms % period_ms) < period_ms / 2u;
}

pwr_ind_state_t pwr_indicator_state(const pwr_snapshot_t *s, bool hotspot)
{
    if (s->lockout) {
        return PWR_IND_TRIP;
    }
    if (s->alerts != 0u) {
        return PWR_IND_ALERT;
    }
    if (s->ota) {
        return PWR_IND_OTA;
    }
    if (s->touch.state == PWR_TOUCH_BINDING) {
        return PWR_IND_BIND;
    }
    if (hotspot) {
        return PWR_IND_HOTSPOT;
    }
    if ((s->touch.state == PWR_TOUCH_LOST || s->touch.channel_conflict) && !s->touch.reachable) {
        return PWR_IND_LINK_ERROR; /* The same rule as the web error text and the HA problem sensor. */
    }
    return s->relay ? PWR_IND_RELAY_ON : PWR_IND_OFF;
}

const char *pwr_indicator_name(pwr_ind_state_t state)
{
    switch (state) {
    case PWR_IND_RELAY_ON:
        return "relay_on";
    case PWR_IND_LINK_ERROR:
        return "link_error";
    case PWR_IND_HOTSPOT:
        return "hotspot";
    case PWR_IND_BIND:
        return "bind";
    case PWR_IND_OTA:
        return "ota";
    case PWR_IND_ALERT:
        return "alert";
    case PWR_IND_TRIP:
        return "trip";
    case PWR_IND_OFF:
    default:
        return "off";
    }
}

pwr_ind_rgb_t pwr_indicator_color(pwr_ind_state_t state, uint32_t now_ms)
{
    pwr_ind_rgb_t c = {0, 0, 0}; /* Dark unless a pattern sets it. */
    uint32_t phase;              /* Position in the OTA period. */
    uint32_t tri;                /* Triangle height, 0 to half the period. */

    switch (state) {
    case PWR_IND_RELAY_ON:
        c.g = PWR_IND_LEVEL;
        break;
    case PWR_IND_LINK_ERROR:
        c.r = PWR_IND_LEVEL;
        c.g = IND_AMBER_G;
        break;
    case PWR_IND_HOTSPOT:
        if (on_phase(now_ms, IND_HOTSPOT_PERIOD_MS)) {
            c.r = c.g = c.b = IND_WHITE;
        }
        break;
    case PWR_IND_BIND:
        if (on_phase(now_ms, IND_BIND_PERIOD_MS)) {
            c.b = PWR_IND_LEVEL;
        }
        break;
    case PWR_IND_OTA:
        phase = now_ms % IND_OTA_PERIOD_MS;
        tri = phase < IND_OTA_PERIOD_MS / 2u ? phase : IND_OTA_PERIOD_MS - phase;
        c.b = (uint8_t)(PWR_IND_LEVEL * tri / (IND_OTA_PERIOD_MS / 2u));
        break;
    case PWR_IND_ALERT:
        if (on_phase(now_ms, IND_ALERT_PERIOD_MS)) {
            c.r = PWR_IND_LEVEL;
        }
        break;
    case PWR_IND_TRIP:
        c.r = PWR_IND_LEVEL;
        break;
    case PWR_IND_OFF:
    default:
        break;
    }
    return c;
}

void pwr_indicator_encode(pwr_ind_rgb_t color, uint8_t out[PWR_IND_FRAME_BYTES])
{
    const uint8_t channel[3] = {color.r, color.g, color.b}; /* Values by index: red, green, blue. */
    size_t i; /* Wire channel. */
    int bit;  /* Bit of the channel, most significant first. */

    for (i = 0; i < 3; i++) {
        for (bit = 7; bit >= 0; bit--) {
            out[i * 8u + (size_t)(7 - bit)] = ((channel[k_order[i]] >> bit) & 1u) != 0u ? PWR_IND_BYTE_ONE : PWR_IND_BYTE_ZERO;
        }
    }
}
