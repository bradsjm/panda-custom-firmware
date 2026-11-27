/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pwr_indicator_logic.c.
 *
 * Invariants. (1) A trip and an alert always show, whatever else is true, because a lit relay must never hide a lockout: the
 * priority order of pwr_ind_state_t is the contract of the status LED. (2) Every state has the colour that the design names
 * (trip red, OTA blue pulse, bind blue blink, link error amber, hotspot white slow blink, relay on green, off dark) at the
 * dim level of 40, and no channel exceeds 40. (3) The WS2812 encoding is one SPI byte per bit (0xF0 for one, 0xC0 for
 * zero), most significant bit first, in the order G, R, B, as decoded from the stock image; a wrong order or bit order would
 * show the wrong colour on the first device. No existing test covers the LED: it is new. The colour order of the real part
 * is inferred, so the test checks the constant, not the hardware. (4) The link error shows only while the Touch is
 * unreachable, the same rule as the web error text and the HA problem sensor; a defect that lights it while the HTTP
 * fallback works would contradict the web UI. The Touch projection test pins reachable itself; only this test pins
 * that the LED reads it. (5) Each state has one frozen wire word for power.indicator of the web state document
 * (products/pwr/API.md); the web page draws the header dot from that word, so a swapped word shows the wrong light. */
#include <string.h>

#include "pwr_indicator_logic.h"
#include "pwr_test.h"

static pwr_snapshot_t snap(void)
{
    pwr_snapshot_t s;
    memset(&s, 0, sizeof(s));
    return s;
}

static void test_priority(void)
{
    pwr_snapshot_t s = snap();
    CHECK(pwr_indicator_state(&s, false) == PWR_IND_OFF);
    s.relay = true;
    CHECK(pwr_indicator_state(&s, false) == PWR_IND_RELAY_ON);
    s.touch.state = PWR_TOUCH_LOST;
    CHECK(pwr_indicator_state(&s, false) == PWR_IND_LINK_ERROR);
    s.touch.reachable = true; /* The HTTP fallback reaches the Touch: no link error, the same rule as web and HA. */
    CHECK(pwr_indicator_state(&s, false) == PWR_IND_RELAY_ON);
    s.touch.reachable = false;
    s.touch.state = PWR_TOUCH_LINKED;
    s.touch.channel_conflict = true;
    CHECK(pwr_indicator_state(&s, false) == PWR_IND_LINK_ERROR);
    CHECK(pwr_indicator_state(&s, true) == PWR_IND_HOTSPOT);          /* A hotspot outranks a link error. */
    s.touch.state = PWR_TOUCH_BINDING;
    CHECK(pwr_indicator_state(&s, true) == PWR_IND_BIND);             /* A bind window outranks the hotspot. */
    s.ota = true;
    CHECK(pwr_indicator_state(&s, true) == PWR_IND_OTA);
    s.alerts = PWR_ALERT_METER_FAIL;
    CHECK(pwr_indicator_state(&s, true) == PWR_IND_ALERT);
    s.alerts = PWR_ALERT_WELDED_RELAY;
    CHECK(pwr_indicator_state(&s, false) == PWR_IND_ALERT);
    s.lockout = true;
    CHECK(pwr_indicator_state(&s, true) == PWR_IND_TRIP);             /* A trip beats everything. */
    s = snap();
    s.lockout = true;
    CHECK(pwr_indicator_state(&s, false) == PWR_IND_TRIP);            /* Also with the relay off. */
    CHECK(PWR_IND_TRIP > PWR_IND_ALERT && PWR_IND_ALERT > PWR_IND_OTA && PWR_IND_OTA > PWR_IND_BIND &&
          PWR_IND_BIND > PWR_IND_HOTSPOT && PWR_IND_HOTSPOT > PWR_IND_LINK_ERROR && PWR_IND_LINK_ERROR > PWR_IND_RELAY_ON &&
          PWR_IND_RELAY_ON > PWR_IND_OFF);
}

static bool same(pwr_ind_rgb_t a, uint8_t r, uint8_t g, uint8_t b)
{
    return a.r == r && a.g == g && a.b == b;
}

/* Contract: pwr_indicator_color() shows each state at the dim level of 40 that the design names, and never writes a
 * channel above 40. The expected brightness is the literal 40, not the production PWR_IND_LEVEL, so a change to that
 * macro cannot move the oracle with the implementation.
 * Defect it catches: a colour function that scales by a wrong level, that lets a blink or triangle pattern exceed the
 * ceiling, or that returns the wrong channel for a state.
 * Why no stronger test: the encoder tests check the wire bytes of a supplied colour, and the real WS2812 part is not
 * host-reachable, so the colour decision is covered only here. */
static void test_colors(void)
{
    pwr_ind_rgb_t c;
    CHECK(same(pwr_indicator_color(PWR_IND_OFF, 0), 0, 0, 0));
    CHECK(same(pwr_indicator_color(PWR_IND_RELAY_ON, 0), 0, 40, 0));
    CHECK(same(pwr_indicator_color(PWR_IND_RELAY_ON, 123456), 0, 40, 0));                 /* Steady. */
    CHECK(same(pwr_indicator_color(PWR_IND_TRIP, 777), 40, 0, 0));
    CHECK(same(pwr_indicator_color(PWR_IND_LINK_ERROR, 500), 40, 18, 0));                 /* Amber, steady. */
    CHECK(same(pwr_indicator_color(PWR_IND_LINK_ERROR, 123456), 40, 18, 0));
    /* Bind: 2 Hz blue blink. */
    CHECK(same(pwr_indicator_color(PWR_IND_BIND, 0), 0, 0, 40));
    CHECK(same(pwr_indicator_color(PWR_IND_BIND, 249), 0, 0, 40));
    CHECK(same(pwr_indicator_color(PWR_IND_BIND, 250), 0, 0, 0));
    CHECK(same(pwr_indicator_color(PWR_IND_BIND, 500), 0, 0, 40));
    /* Hotspot: white 24 on every channel, 1 s on and 1 s off. */
    CHECK(same(pwr_indicator_color(PWR_IND_HOTSPOT, 0), 24, 24, 24));
    CHECK(same(pwr_indicator_color(PWR_IND_HOTSPOT, 999), 24, 24, 24));
    CHECK(same(pwr_indicator_color(PWR_IND_HOTSPOT, 1000), 0, 0, 0));
    CHECK(same(pwr_indicator_color(PWR_IND_HOTSPOT, 1999), 0, 0, 0));
    CHECK(same(pwr_indicator_color(PWR_IND_HOTSPOT, 2000), 24, 24, 24));
    /* Alert: red 1 Hz, distinct from the steady trip, with no green or blue at any phase. */
    CHECK(same(pwr_indicator_color(PWR_IND_ALERT, 0), 40, 0, 0));
    CHECK(same(pwr_indicator_color(PWR_IND_ALERT, 499), 40, 0, 0));
    CHECK(same(pwr_indicator_color(PWR_IND_ALERT, 500), 0, 0, 0));
    CHECK(same(pwr_indicator_color(PWR_IND_ALERT, 999), 0, 0, 0));
    /* OTA: a blue triangle from dark up to the full level at 750 ms and back, with no red or green. */
    CHECK(same(pwr_indicator_color(PWR_IND_OTA, 0), 0, 0, 0));
    CHECK(same(pwr_indicator_color(PWR_IND_OTA, 375), 0, 0, 20));
    CHECK(same(pwr_indicator_color(PWR_IND_OTA, 750), 0, 0, 40));
    CHECK(same(pwr_indicator_color(PWR_IND_OTA, 1125), 0, 0, 20));
    CHECK(same(pwr_indicator_color(PWR_IND_OTA, 1500), 0, 0, 0));
    /* Dim: no pattern exceeds the level at any time. */
    for (int st = PWR_IND_OFF; st <= PWR_IND_TRIP; st++) {
        for (uint32_t t = 0; t < 4000; t += 7) {
            c = pwr_indicator_color((pwr_ind_state_t)st, t);
            CHECK(c.r <= 40 && c.g <= 40 && c.b <= 40);
        }
    }
}

/* Contract: pwr_indicator_name() returns the frozen wire word of each state, and "off" for a value outside the enum.
 * Defect it catches: a swapped or misspelled word, which the web page would draw as another light.
 * Why no stronger test: test/host/pwr_web checks two words end to end through the state document; only this test pins
 * every word. */
static void test_names(void)
{
    CHECK(strcmp(pwr_indicator_name(PWR_IND_OFF), "off") == 0);
    CHECK(strcmp(pwr_indicator_name(PWR_IND_RELAY_ON), "relay_on") == 0);
    CHECK(strcmp(pwr_indicator_name(PWR_IND_LINK_ERROR), "link_error") == 0);
    CHECK(strcmp(pwr_indicator_name(PWR_IND_HOTSPOT), "hotspot") == 0);
    CHECK(strcmp(pwr_indicator_name(PWR_IND_BIND), "bind") == 0);
    CHECK(strcmp(pwr_indicator_name(PWR_IND_OTA), "ota") == 0);
    CHECK(strcmp(pwr_indicator_name(PWR_IND_ALERT), "alert") == 0);
    CHECK(strcmp(pwr_indicator_name(PWR_IND_TRIP), "trip") == 0);
    CHECK(strcmp(pwr_indicator_name((pwr_ind_state_t)99), "off") == 0);
}

static void test_encoding(void)
{
    uint8_t f[PWR_IND_FRAME_BYTES];
    pwr_ind_rgb_t black = {0, 0, 0};
    pwr_ind_rgb_t green = {0, 0xFF, 0};
    pwr_ind_rgb_t red = {0xFF, 0, 0};
    pwr_ind_rgb_t blue = {0, 0, 0x01};
    pwr_ind_rgb_t mix = {0x80, 0x01, 0xA5};
    pwr_indicator_encode(black, f);
    for (int i = 0; i < PWR_IND_FRAME_BYTES; i++) CHECK(f[i] == 0xC0);
    pwr_indicator_encode(green, f);                                  /* Green goes first on the wire. */
    for (int i = 0; i < 8; i++) CHECK(f[i] == 0xF0);
    for (int i = 8; i < 24; i++) CHECK(f[i] == 0xC0);
    pwr_indicator_encode(red, f);                                    /* Red second. */
    for (int i = 0; i < 8; i++) CHECK(f[i] == 0xC0);
    for (int i = 8; i < 16; i++) CHECK(f[i] == 0xF0);
    for (int i = 16; i < 24; i++) CHECK(f[i] == 0xC0);
    pwr_indicator_encode(blue, f);                                   /* Blue last, and the lowest bit is the last byte. */
    for (int i = 0; i < 23; i++) CHECK(f[i] == 0xC0);
    CHECK(f[23] == 0xF0);
    pwr_indicator_encode(mix, f);                                    /* Most significant bit first: G 0x01, R 0x80, B 0xA5. */
    {
        const uint8_t g[8] = {0, 0, 0, 0, 0, 0, 0, 1};
        const uint8_t r[8] = {1, 0, 0, 0, 0, 0, 0, 0};
        const uint8_t b[8] = {1, 0, 1, 0, 0, 1, 0, 1};
        for (int i = 0; i < 8; i++) {
            CHECK(f[i] == (g[i] ? 0xF0 : 0xC0));
            CHECK(f[8 + i] == (r[i] ? 0xF0 : 0xC0));
            CHECK(f[16 + i] == (b[i] ? 0xF0 : 0xC0));
        }
    }
    CHECK(PWR_IND_FRAME_BYTES == 24 && PWR_IND_BYTE_ONE == 0xF0 && PWR_IND_BYTE_ZERO == 0xC0);
}

int main(void)
{
    RUN(test_priority);
    RUN(test_colors);
    RUN(test_names);
    RUN(test_encoding);
    REPORT();
}
