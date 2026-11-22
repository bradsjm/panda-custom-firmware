/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pwr_touch_logic.c and the pwr_touch.c adapter: envelope and AA codecs, golden message sizes, the ADF3
 * vector, low-byte-first CRC, commands 1 to 5, 0, 6, and 7 and credentials, every status offset, generated link
 * timelines (hello, fallback, poll, keepalive, loss, late wakes), binding (window, dwell, acknowledgements, stale
 * generations, replacement), unbind including a failed ESP-NOW send, record persistence retries, the record codec,
 * rejection without effects, HTTP presence and its pause rule, channel follow, and the cmd rejection above 8. No key
 * bytes, MACs of devices, SSIDs, or passwords of real networks appear here: all addresses and strings are placeholders.
 *
 * Contract: the Touch wire format and link state machine follow products/pwr/API.md and the phase4 contract: the
 * documented AA frame and 12-byte envelope, one admission path for ESP-NOW and HTTP, the 180 s HTTP presence window,
 * a 15 s dwell per legal channel, a 10 s lost threshold, and the peer record as the only persistent state.
 * Defect that makes these tests fail: a frame or envelope byte at the wrong place, a shared CRC error, a command
 * mapped to the wrong owner action, an admission path that accepts a stale, foreign, or oversized message, a link
 * that binds or loses at the wrong time, a record write or erase that does not follow the outcome, or an unbind that
 * a failed send can roll back.
 * Why no stronger test covers it: the adapter and the link logic drive the real ESP-NOW and NVS drivers, which need
 * ESP-IDF or a device. The pure logic is the whole reachable decision layer; the one adapter test drives the real
 * pwr_touch.c against ESP-NOW and NVS stubs at the driver boundary only. */
#include <math.h>
#include <string.h>

#include "esp_now.h"
#include "esp_timer.h"
#include "nvs.h"
#include "pwr_sim.h"
#include "pwr_touch.h"
#include "pwr_touch_logic.h"
#include "pd_net_policy.h"

/* ---------------------------------------------------------------- fixtures */

static const uint8_t OWN[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};   /* Placeholder station address. */
static const uint8_t PEER[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x02};  /* Placeholder Touch address. */
static const uint8_t PEER2[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x03}; /* Second placeholder Touch address. */
static const uint8_t BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

typedef struct {
    pwr_touch_logic_t s;
    int64_t now;
    pwr_touch_effects_t fx;
} H;

static pwr_touch_peer_t mkpeer(const uint8_t *a, uint8_t ch)
{
    pwr_touch_peer_t p;
    memcpy(p.addr, a, 6);
    p.channel = ch;
    return p;
}

/* Builds a message from the Touch. */
static void rx_make(pwr_touch_rx_t *rx, const uint8_t *src, uint32_t gen, uint8_t ch, int64_t arrival,
                    uint8_t type, uint8_t state, const uint8_t *body, size_t n)
{
    memset(rx, 0, sizeof(*rx));
    memcpy(rx->source, src, 6);
    memcpy(rx->destination, OWN, 6);
    rx->channel = ch;
    rx->arrival_us = arrival;
    rx->generation = gen;
    rx->data[0] = type;
    rx->data[1] = state;
    rx->data[2] = PWR_TOUCH_MAGIC_TO_PWR;
    rx->data[3] = PWR_TOUCH_CLASS_TOUCH;
    rx->data[4] = PWR_TOUCH_FLAGS_TOUCH;
    memcpy(rx->data + 5, OWN, 6);
    rx->data[11] = (uint8_t)n;
    if (n) memcpy(rx->data + 12, body, n);
    rx->length = (uint16_t)(12 + n);
}

/* Builds a 05/05 message carrying one AA frame. */
static void rx_frame(pwr_touch_rx_t *rx, uint32_t gen, int64_t arrival, uint8_t cmd, const uint8_t *body, size_t n)
{
    uint8_t f[300];
    size_t fl = pwr_touch_encode_frame(cmd, body, n, f, sizeof(f));
    rx_make(rx, PEER, gen, 6, arrival, 5, 5, f, fl);
}

static void h_event(H *h, const pwr_touch_input_t *ev)
{
    pwr_touch_logic_event(&h->s, ev, h->now, &h->fx);
}

static void h_tick(H *h, int64_t t)
{
    h->now = t;
    pwr_touch_logic_tick(&h->s, t, &h->fx);
}

static void h_rx(H *h, const pwr_touch_rx_t *rx)
{
    pwr_touch_input_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_TOUCH_EV_RX;
    ev.rx = *rx;
    h_event(h, &ev);
}

static void h_done(H *h, pwr_touch_done_kind_t k, bool ok, uint32_t gen)
{
    pwr_touch_input_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_TOUCH_EV_DONE;
    ev.done = k;
    ev.ok = ok;
    ev.generation = gen;
    h_event(h, &ev);
}

static void h_simple(H *h, pwr_touch_event_kind_t k)
{
    pwr_touch_input_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = k;
    h_event(h, &ev);
}

/* Network status with the legal list 1..13. */
static pwr_touch_net_t net_legal(uint32_t gen, bool ready, bool ok, uint8_t ch)
{
    pwr_touch_net_t n;
    int i;
    memset(&n, 0, sizeof(n));
    n.generation = gen;
    n.ready = ready;
    n.channel_ok = ok;
    n.channel = ch;
    for (i = 0; i < 13; i++) n.legal[i] = (uint8_t)(i + 1);
    n.legal_count = 13;
    return n;
}

static void h_net(H *h, pwr_touch_net_t net)
{
    pwr_touch_input_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_TOUCH_EV_NET;
    ev.net = net;
    h_event(h, &ev);
}

/* Acknowledges the latest channel request. */
static void h_ack(H *h, uint8_t ch)
{
    h_net(h, net_legal(h->s.net_gen, true, true, ch));
}

static void h_init(H *h, const pwr_touch_peer_t *stored, int64_t t)
{
    memset(h, 0, sizeof(*h));
    pwr_touch_logic_init(&h->s, stored, t);
    pwr_touch_logic_set_own(&h->s, OWN);
    h->now = t;
}

/* Stored peer on channel 6, booted, installed, hello sent at t0. Returns t0. */
static int64_t h_hello(H *h, int64_t t0)
{
    pwr_touch_peer_t p = mkpeer(PEER, 6);
    h_init(h, &p, t0);
    h_tick(h, t0);
    h_done(h, PWR_TOUCH_DONE_PEER_ADD, true, h->s.generation);
    return t0;
}

/* HELLO plus a poll at t0+0.2 s: LINKED with last_rx at t0+0.2 s. Returns the poll arrival time. */
static int64_t h_linked(H *h, int64_t t0)
{
    pwr_touch_rx_t rx;
    h_hello(h, t0);
    h->now = t0 + US(0.2);
    rx_frame(&rx, h->s.generation, h->now, 1, NULL, 0);
    h_rx(h, &rx);
    return h->now;
}

static bool fx_quiet(const pwr_touch_effects_t *fx)
{
    pwr_touch_effects_t z;
    memset(&z, 0, sizeof(z));
    z.generation = fx->generation;
    z.diag = fx->diag;
    return memcmp(&z, fx, sizeof(z)) == 0;
}

/* Starts the bind window from DISABLED with the legal list known; the first channel is requested. */
static void h_bind(H *h, int64_t t)
{
    h_init(h, NULL, t);
    h_net(h, net_legal(0, false, false, 0));
    h->now = t;
    h_simple(h, PWR_TOUCH_EV_BIND_START);
}

static pwr_touch_snapshot_t snap(const H *h)
{
    pwr_touch_snapshot_t s;
    pwr_touch_logic_snapshot(&h->s, h->now, &s);
    return s;
}

/* ---------------------------------------------------------------- envelope goldens */

/* Contract: the message encoder writes the documented advertisement, hello, link-up, keepalive, unbind and status
 * envelopes byte for byte, and the envelope decoder reads a literal 115-byte Touch message as a 103-byte body.
 * Defect it catches: a wrong type, state, magic, destination, body length or total length in an outbound message.
 * Why no stronger test: the link timelines check the transmission kind and destination of effects, not the bytes on
 * the wire; no device trace is available on the host, so the golden bytes are the strongest check. */
static void test_envelope_goldens(void)
{
    uint8_t m[300];
    size_t n;
    pwr_touch_envelope_t e;
    uint8_t body[110];
    pwr_touch_rx_t rx;
    static const uint8_t adv_head[12] = {0x01, 0x01, 0xE1, 0xCE, 0x0F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x4D};
    uint8_t exp[12];
    int i;

    /* Advertisement: type/state 01 01, broadcast, body length 77 of zeros: 89 bytes. */
    n = pwr_touch_encode_message(PWR_TOUCH_TX_ADVERT, BCAST, NULL, 0, m, sizeof(m));
    CHECK(n == 89 && memcmp(m, adv_head, 12) == 0);
    for (i = 12; i < 89; i++) CHECK(m[i] == 0);
    CHECK(pwr_touch_decode_envelope(m, n, &e) && e.type == 1 && e.state == 1 && e.body_len == 77 && e.body == m + 12);
    /* Hello, link-up, keepalive: 12 bytes each, PWR identity E1 CE 0F, destination the peer. */
    memcpy(exp, (uint8_t[]){0x04, 0x04, 0xE1, 0xCE, 0x0F}, 5);
    memcpy(exp + 5, PEER, 6);
    exp[11] = 0;
    n = pwr_touch_encode_message(PWR_TOUCH_TX_HELLO, PEER, NULL, 0, m, sizeof(m));
    CHECK(n == 12 && memcmp(m, exp, 12) == 0);
    exp[0] = 0x05; exp[1] = 0x05;
    n = pwr_touch_encode_message(PWR_TOUCH_TX_LINKUP, PEER, NULL, 0, m, sizeof(m));
    CHECK(n == 12 && memcmp(m, exp, 12) == 0);
    exp[0] = 0x08; exp[1] = 0x05;
    n = pwr_touch_encode_message(PWR_TOUCH_TX_KEEPALIVE, PEER, NULL, 0, m, sizeof(m));
    CHECK(n == 12 && memcmp(m, exp, 12) == 0);
    /* Unbind: 04 05, body 5A A5: 14 bytes. */
    n = pwr_touch_encode_message(PWR_TOUCH_TX_UNBIND, PEER, NULL, 0, m, sizeof(m));
    CHECK(n == 14 && m[0] == 0x04 && m[1] == 0x05 && m[11] == 2 && m[12] == 0x5A && m[13] == 0xA5);
    /* Status message: 05 05 around the 67-byte frame: 79 bytes. */
    {
        uint8_t pl[60], f[70];
        size_t fl;
        memset(pl, 0, sizeof(pl));
        fl = pwr_touch_encode_frame(1, pl, 60, f, sizeof(f));
        CHECK(fl == 67);
        n = pwr_touch_encode_message(PWR_TOUCH_TX_STATUS, PEER, f, fl, m, sizeof(m));
        CHECK(n == 79 && m[0] == 5 && m[1] == 5 && m[11] == 67 && memcmp(m + 12, f, 67) == 0);
    }
    /* Capacity, null destination, and body checks. */
    CHECK(pwr_touch_encode_message(PWR_TOUCH_TX_ADVERT, BCAST, NULL, 0, m, 88) == 0);
    CHECK(pwr_touch_encode_message(PWR_TOUCH_TX_HELLO, NULL, NULL, 0, m, 300) == 0);
    CHECK(pwr_touch_encode_message(PWR_TOUCH_TX_STATUS, PEER, NULL, 0, m, 300) == 0);
    CHECK(pwr_touch_encode_message(PWR_TOUCH_TX_NONE, PEER, NULL, 0, m, 300) == 0);
    CHECK(pwr_touch_encode_message(PWR_TOUCH_TX_STATUS, PEER, m, 239, m + 100, 400) == 0);
    /* Touch-side raw credentials: the product decoder must read the literal envelope body, not the rx_make fixture. */
    memset(body, 0, sizeof(body));
    rx_make(&rx, PEER, 1, 6, 0, 4, 4, body, 103);
    CHECK(rx.length == 115 && pwr_touch_decode_envelope(rx.data, rx.length, &e) && e.body_len == 103);
}

static void test_envelope_decode_lengths(void)
{
    uint8_t m[300];
    pwr_touch_envelope_t e;
    size_t n;
    memset(m, 0, sizeof(m));
    for (n = 0; n < 12; n++) CHECK(!pwr_touch_decode_envelope(m, n, &e));          /* Lengths 0..11. */
    CHECK(pwr_touch_decode_envelope(m, 12, &e) && e.body == NULL && e.body_len == 0);
    m[11] = 1;
    CHECK(!pwr_touch_decode_envelope(m, 12, &e));                                 /* Declared more than present. */
    CHECK(pwr_touch_decode_envelope(m, 13, &e) && e.body == m + 12);
    CHECK(!pwr_touch_decode_envelope(m, 14, &e));                                 /* Declared less than present. */
    m[11] = 238;
    CHECK(pwr_touch_decode_envelope(m, 250, &e) && e.body_len == 238);            /* Largest message. */
    m[11] = 239;
    CHECK(!pwr_touch_decode_envelope(m, 251, &e));                                /* Above 250. */
    CHECK(!pwr_touch_decode_envelope(NULL, 12, &e) && !pwr_touch_decode_envelope(m, 12, NULL));
}

/* ---------------------------------------------------------------- CRC and frames */

static void adf3_payload(uint8_t *pl)
{
    memset(pl, 0, 60);
    memcpy(pl + 1, "192.168.3.71", 12);
    pl[20] = 0xFB; pl[21] = 0xE9; pl[22] = 0x64; pl[23] = 0x43;
    pl[36] = 0x46; pl[37] = 0x55; pl[38] = 0x44; pl[39] = 0x42;
    pl[40] = 0x01;
}

static void test_adf3_vector(void)
{
    uint8_t pl[60], buf[62], f[70];
    size_t n;
    adf3_payload(pl);
    buf[0] = 0x01;
    buf[1] = 0x3C;
    memcpy(buf + 2, pl, 60);
    CHECK(pwr_touch_crc16(buf, 62) == 0xADF3);
    n = pwr_touch_encode_frame(1, pl, 60, f, sizeof(f));
    CHECK(n == 67 && f[0] == 0xAA && f[1] == 0x01 && f[2] == 0x3C);
    CHECK(f[63] == 0xF3 && f[64] == 0xAD && f[65] == 0x5A && f[66] == 0xA5);      /* Low byte first, then tail. */
    CHECK(memcmp(f + 3, pl, 60) == 0);
    /* A status frame is PWR-to-Touch traffic: a poll with 60 bytes is not accepted as a command. */
    CHECK(!pwr_touch_decode_frame(f, n, NULL));
}

/* Contract: the encoder writes the CRC-16/MODBUS of the frame low byte first and the decoder rejects the high-first
 * order. The expected CRC bytes are the literal results of an independent calculation for each fixture.
 * Defect it catches: a CRC written in the wrong byte order, or a decode that accepts it.
 * Why no stronger test: the corruption sweep proves that a changed byte is rejected, but it never pins the correct
 * CRC value of a known frame, so a shared encoder/checker error would pass it. */
static void test_crc_low_first_and_high_first_rejected(void)
{
    uint8_t f[20], body[4] = {60, 0, 0, 0};
    pwr_touch_command_t c;
    uint8_t t;
    size_t n = pwr_touch_encode_frame(4, body, 4, f, sizeof(f));
    CHECK(n == 11 && pwr_touch_decode_frame(f, n, &c) && c.kind == PWR_TOUCH_CMD_DURATION && c.seconds == 60);
    CHECK(f[7] == 0xFC && f[8] == 0x0F);               /* CRC of 04 04 3C 00 00 00, low byte first. */
    CHECK(f[7] != f[8]);                                                          /* The swap below is a real change. */
    t = f[7]; f[7] = f[8]; f[8] = t;
    CHECK(!pwr_touch_decode_frame(f, n, &c));                                     /* High byte first is rejected. */
    /* Known vector value: CRC of the empty poll header 01 00 is 2000, so the low byte is 00 and the high byte 20. */
    {
        uint8_t poll[7];
        n = pwr_touch_encode_frame(1, NULL, 0, poll, sizeof(poll));
        CHECK(n == 7 && poll[3] == 0x00 && poll[4] == 0x20 && poll[5] == 0x5A && poll[6] == 0xA5);
    }
}

/* Contract: every one-bit change to an AA frame fails the CRC, for every accepted command shape. The carrier commands
 * 6 and 7 replace 9 and 200 because a number above 8 is now rejected before the CRC check can matter.
 * Defect it catches: a CRC check that accepts a corrupted frame. The admission test that rejects a number above 8 is
 * separate; this test keeps the full byte-position coverage with commands that remain accepted. */
static void test_crc_corruption_every_position(void)
{
    uint8_t f[300], g[300], pl[231];
    size_t n, i;
    int bit, which;
    pwr_touch_command_t c;
    for (i = 0; i < sizeof(pl); i++) pl[i] = (uint8_t)(i * 7 + 3);
    for (which = 0; which < 5; which++) {
        switch (which) {
        case 0: n = pwr_touch_encode_frame(1, NULL, 0, f, sizeof(f)); break;
        case 1: pl[0] = 0; pl[1] = 1; n = pwr_touch_encode_frame(2, pl, 2, f, sizeof(f)); break;
        case 2: n = pwr_touch_encode_frame(4, (uint8_t[]){0x3C, 0, 0, 0}, 4, f, sizeof(f)); break;
        case 3: n = pwr_touch_encode_frame(6, pl, 100, f, sizeof(f)); break; /* Accepted unknown command. */
        default: n = pwr_touch_encode_frame(7, pl, 231, f, sizeof(f)); break;
        }
        CHECK(pwr_touch_decode_frame(f, n, &c));                                  /* The original is valid. */
        for (i = 0; i < n; i++) {
            for (bit = 0; bit < 8; bit++) {
                memcpy(g, f, n);
                g[i] ^= (uint8_t)(1u << bit);
                CHECK(!pwr_touch_decode_frame(g, n, &c));                         /* Every one-bit change fails. */
            }
        }
        CHECK(!pwr_touch_decode_frame(f, n - 1, &c) && !pwr_touch_decode_frame(f, n + 1, &c));
    }
}

/* Contract: an AA frame round-trips through the encoder and the parser for every payload length 0 to 231, and command
 * numbers 0, 6, and 7 remain well formed while a number above 8 is rejected. The roundtrip carrier is now cmd 6.
 * Defect it catches: a parser that accepts a command number above 8, or an encoder and parser that disagree on length.
 * The admission test below checks the rejection through the link paths; this test keeps the length sweep. */
static void test_encode_decode_roundtrip(void)
{
    uint8_t pl[231], f[300];
    pwr_touch_command_t c;
    size_t n, i, fl;
    for (i = 0; i < sizeof(pl); i++) pl[i] = (uint8_t)(i * 13 + 5);
    for (n = 0; n <= 231; n++) {
        fl = pwr_touch_encode_frame(6, pl, n, f, sizeof(f));
        CHECK(fl == n + 7);
        CHECK(pwr_touch_decode_frame(f, fl, &c) && c.kind == PWR_TOUCH_CMD_UNKNOWN && c.cmd == 6 && c.n == n);
        CHECK(n == 0 ? c.payload == NULL : memcmp(c.payload, pl, n) == 0);
        CHECK(pwr_touch_encode_frame(6, pl, n, f, n + 6) == 0);                   /* Capacity one short. */
    }
    CHECK(pwr_touch_encode_frame(6, NULL, 1, f, sizeof(f)) == 0);
    CHECK(pwr_touch_encode_frame(6, pl, 256, f, 400) == 0);
    CHECK(pwr_touch_encode_frame(6, pl, 4, NULL, 10) == 0);
    /* Command numbers 0, 6, and 7 are well-formed and carry no kind; a number above 8 is rejected like the stock
     * parser, so a frame cannot reach the owner with it. */
    for (i = 0; i < 256; i++) {
        bool accepted = i == 0 || i == 6 || i == 7;
        fl = pwr_touch_encode_frame((uint8_t)i, pl, 3, f, sizeof(f));
        if (accepted) {
            CHECK(pwr_touch_decode_frame(f, fl, &c) && c.kind == PWR_TOUCH_CMD_UNKNOWN && c.cmd == (uint8_t)i);
        } else if (i > 8) {
            CHECK(!pwr_touch_decode_frame(f, fl, &c));
        }
    }
    CHECK(!pwr_touch_decode_frame(NULL, 7, &c));
    CHECK(!pwr_touch_decode_frame(f, 6, &c));
    /* Bad head and bad tail on an otherwise valid frame. */
    fl = pwr_touch_encode_frame(1, NULL, 0, f, sizeof(f));
    f[0] = 0xAB;
    CHECK(!pwr_touch_decode_frame(f, fl, &c));
    f[0] = 0xAA; f[5] = 0x5B;
    CHECK(!pwr_touch_decode_frame(f, fl, &c));
    f[5] = 0x5A; f[6] = 0xA4;
    CHECK(!pwr_touch_decode_frame(f, fl, &c));
}

/* ---------------------------------------------------------------- commands 1 to 5 and credentials */

/* Decodes a command built from cmd and a payload; returns true when accepted. */
static bool dec(uint8_t cmd, const uint8_t *body, size_t n, pwr_touch_command_t *c)
{
    uint8_t f[300];
    size_t fl = pwr_touch_encode_frame(cmd, body, n, f, sizeof(f));
    return pwr_touch_decode_frame(f, fl, c);
}

static void test_cmd1_poll_exact_length(void)
{
    pwr_touch_command_t c;
    uint8_t b[2] = {0, 0};
    CHECK(dec(1, NULL, 0, &c) && c.kind == PWR_TOUCH_CMD_POLL && c.n == 0);
    CHECK(!dec(1, b, 1, &c) && !dec(1, b, 2, &c));
}

static void test_cmd2_all_selectors(void)
{
    pwr_touch_command_t c;
    int sel, val;
    uint8_t b[3];
    for (sel = 0; sel < 256; sel++) {
        for (val = 0; val < 256; val++) {
            bool ok;
            b[0] = (uint8_t)sel;
            b[1] = (uint8_t)val;
            ok = dec(2, b, 2, &c);
            if (sel > 4) {
                CHECK(!ok);                                                       /* Unknown selector. */
            } else if (sel == 2) {
                CHECK(ok && c.kind == PWR_TOUCH_CMD_SET && c.selector == PWR_TOUCH_SEL_COUNTDOWN && c.value == val); /* Countdown control: any value decodes. */
            } else {
                CHECK(ok == (val <= 1));                                          /* Booleans only. */
                if (ok) CHECK(c.selector == sel && c.value == val);
            }
        }
    }
    b[2] = 0;
    CHECK(!dec(2, b, 0, &c) && !dec(2, b, 1, &c) && !dec(2, b, 3, &c));
}

static void test_cmd3_scaling_and_low_bit(void)
{
    pwr_touch_command_t c;
    uint8_t bed[2] = {0x00, 0x28}, nozzle[2] = {0x01, 0x64}, v[2];
    int val;
    CHECK(dec(3, bed, 2, &c) && c.kind == PWR_TOUCH_CMD_LIMIT && c.selector == 0 && c.degrees_c == 20);
    CHECK(dec(3, nozzle, 2, &c) && c.kind == PWR_TOUCH_CMD_LIMIT && c.selector == 1 && c.degrees_c == 50);
    for (val = 0; val < 256; val++) {
        v[0] = 0; v[1] = (uint8_t)val;
        CHECK(dec(3, v, 2, &c));
        CHECK(c.kind == PWR_TOUCH_CMD_LIMIT);                                         /* Flag 0 and flag 1 are both limits. */
        CHECK(c.degrees_c == (val >> 1) && c.degrees_c <= 127);                       /* The limit is bits 1 to 7; bit 0 is ignored. */
        CHECK(c.selector == 0 && c.value == val);
    }
    v[0] = 2; v[1] = 0x28;
    CHECK(!dec(3, v, 2, &c));                                                     /* Unknown index. */
    v[0] = 255;
    CHECK(!dec(3, v, 2, &c));
    CHECK(!dec(3, v, 0, &c) && !dec(3, v, 1, &c));
    {
        uint8_t three[3] = {0, 0x28, 0};
        CHECK(!dec(3, three, 3, &c));
    }
}

static void test_cmd4_duration_boundaries(void)
{
    pwr_touch_command_t c;
    static const struct { uint32_t v; bool ok; } cases[] = {
        {0, false}, {1, true}, {60, true}, {120, true}, {86399, true}, {86400, true}, {86401, false},
        {0x01000000u, false}, {0xFFFFFFFFu, false}, {0x80000000u, false}};
    size_t i;
    uint8_t b[5];
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        b[0] = (uint8_t)cases[i].v; b[1] = (uint8_t)(cases[i].v >> 8);
        b[2] = (uint8_t)(cases[i].v >> 16); b[3] = (uint8_t)(cases[i].v >> 24);
        CHECK(dec(4, b, 4, &c) == cases[i].ok);
        if (cases[i].ok) CHECK(c.kind == PWR_TOUCH_CMD_DURATION && c.seconds == cases[i].v);
    }
    b[0] = 60; b[1] = b[2] = b[3] = b[4] = 0;
    CHECK(!dec(4, b, 0, &c) && !dec(4, b, 2, &c) && !dec(4, b, 3, &c) && !dec(4, b, 5, &c));
    CHECK(dec(4, (uint8_t[]){0x3C, 0, 0, 0}, 4, &c) && c.seconds == 60);          /* Observed example. */
    CHECK(dec(4, (uint8_t[]){0x78, 0, 0, 0}, 4, &c) && c.seconds == 120);         /* Observed example. */
}

static void test_cmd5_energy_reset_shape(void)
{
    pwr_touch_command_t c;
    uint8_t b[1] = {0};
    CHECK(dec(5, NULL, 0, &c) && c.kind == PWR_TOUCH_CMD_ENERGY_RESET);
    CHECK(!dec(5, b, 1, &c));
}

/* Builds a 103-byte credential record from two strings, padded with NUL. */
static void cred_rec(uint8_t *rec, const char *ssid, const char *pass)
{
    memset(rec, 0, PWR_TOUCH_CRED_LEN);
    memcpy(rec, ssid, strlen(ssid));
    memcpy(rec + 33, pass, strlen(pass));
    rec[98] = 0x11; rec[99] = 0x22; rec[102] = 1;                                 /* Ignored tail. */
}

/* Fills the SSID field with 33 nonzero bytes: no terminator. */
static void unterm_ssid(uint8_t *rec)
{
    memset(rec, 'x', PWR_TOUCH_SSID_FIELD);
}

/* Fills the password field with 65 nonzero bytes: no terminator. */
static void unterm_pass(uint8_t *rec)
{
    memset(rec + PWR_TOUCH_SSID_FIELD, 'x', PWR_TOUCH_PASS_FIELD);
}

static void test_credentials_decode_and_termination(void)
{
    uint8_t rec[110];
    pwr_touch_credentials_t c;
    pwr_touch_command_t cmd;
    char s32[33], p64[65];
    memset(s32, 'a', 32); s32[32] = 0;
    memset(p64, 'b', 64); p64[64] = 0;
    cred_rec(rec, "net-x", "pw-x");
    CHECK(pwr_touch_decode_credentials(rec, 103, &c) && strcmp(c.ssid, "net-x") == 0 && strcmp(c.password, "pw-x") == 0);
    cred_rec(rec, s32, p64);                                                      /* Longest terminated strings. */
    CHECK(pwr_touch_decode_credentials(rec, 103, &c) && strlen(c.ssid) == 32 && strlen(c.password) == 64);
    cred_rec(rec, "", "");
    CHECK(pwr_touch_decode_credentials(rec, 103, &c) && c.ssid[0] == 0 && c.password[0] == 0);
    cred_rec(rec, s32, "p");
    rec[32] = 'a';                                                                /* SSID fills all 33 bytes. */
    CHECK(!pwr_touch_decode_credentials(rec, 103, &c));
    cred_rec(rec, "s", p64);
    rec[97] = 'b';                                                                /* Password fills all 65 bytes. */
    CHECK(!pwr_touch_decode_credentials(rec, 103, &c));
    cred_rec(rec, "s", "p");
    CHECK(!pwr_touch_decode_credentials(rec, 102, &c) && !pwr_touch_decode_credentials(rec, 104, &c));
    CHECK(!pwr_touch_decode_credentials(NULL, 103, &c));
    CHECK(pwr_touch_decode_credentials(rec, 103, NULL));
    /* The framed form (cmd 8) applies the same rules. */
    cred_rec(rec, "s", "p");
    CHECK(dec(8, rec, 103, &cmd) && cmd.kind == PWR_TOUCH_CMD_CREDENTIALS && cmd.n == 103);
    unterm_ssid(rec);
    CHECK(!dec(8, rec, 103, &cmd));
    CHECK(!dec(8, rec, 102, &cmd) && !dec(8, rec, 104, &cmd) && !dec(8, rec, 0, &cmd));
}

/* ---------------------------------------------------------------- status payload */

static pwr_snapshot_t sample_power(void)
{
    pwr_snapshot_t p;
    memset(&p, 0, sizeof(p));
    p.relay = true;
    p.usb1 = true;
    p.usb1_follow = true;
    p.auto_off = true;
    p.voltage_ok = p.current_ok = p.power_ok = p.frequency_ok = true;
    p.voltage_v = 230.0;
    p.current_a = 0.5;
    p.power_w = 115.0;
    p.frequency_hz = 50.0;
    p.energy_kwh_valid = true;
    p.energy_counting = true;
    p.energy_kwh = 1.25;
    return p;
}

static pwr_settings_t sample_settings(void)
{
    pwr_settings_t s;
    memset(&s, 0, sizeof(s));
    s.countdown_s = 0x01020304u;
    return s;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Contract: the 67-byte cmd-1 status frame has the documented field offsets, the literal CRC EF C9 at bytes 63 and 64,
 * and the 5A A5 tail. The CRC is the independently calculated CRC-16/MODBUS of the literal payload, not the result of
 * the production CRC function, so a shared encoder/CRC error cannot pass.
 * Defect it catches: a field written at the wrong offset, a body length that differs from 60, or a wrong or misplaced
 * checksum.
 * Why no stronger test: this is the only test that reads the whole status payload from a fully populated snapshot. */
static void test_status_offsets(void)
{
    pwr_snapshot_t p = sample_power();
    pwr_settings_t cfg = sample_settings();
    uint8_t f[67], *pl = f + 3;
    int i;
    float v;
    pwr_touch_command_t c;
    CHECK(pwr_touch_encode_status(&p, &cfg, 20, 50, "192.168.3.71", f, sizeof(f)) == 67);
    CHECK(f[0] == 0xAA && f[1] == 1 && f[2] == 60 && f[65] == 0x5A && f[66] == 0xA5);
    CHECK(f[63] == 0xC9 && f[64] == 0xEF);                /* CRC of 01 3C and the literal 60-byte payload, low first. */
    CHECK(pl[0] == 1);                                                            /* Relay in bit 0, no other bit. */
    CHECK(memcmp(pl + 1, "192.168.3.71", 13) == 0);                              /* ASCIIZ at 1..12. */
    for (i = 14; i < 20; i++) CHECK(pl[i] == 0);                                  /* Zero padding and 17..19. */
    CHECK(pl[20] == 0x00 && pl[21] == 0x00 && pl[22] == 0x66 && pl[23] == 0x43);  /* 230.0f little-endian. */
    memcpy(&v, pl + 24, 4); CHECK(v == 0.5f);
    memcpy(&v, pl + 28, 4); CHECK(v == 115.0f);
    memcpy(&v, pl + 32, 4); CHECK(v == 1.25f);
    memcpy(&v, pl + 36, 4); CHECK(v == 50.0f);
    CHECK(pl[40] == 1 && pl[41] == 1 && pl[42] == 0 && pl[43] == 1 && pl[44] == 1); /* 42: no countdown. */
    for (i = 45; i < 48; i++) CHECK(pl[i] == 0);
    CHECK(pl[48] == 20 && pl[49] == 50);                                          /* Raw cmd 3 values as passed. */
    CHECK(pl[50] == 0 && pl[51] == 0);
    CHECK(le32(pl + 52) == 0x01020304u && le32(pl + 56) == 0x01020304u);          /* Idle: time left is the duration. */
    /* Contract: byte 42 and bytes 56..59 report the countdown as the stock firmware does, so the Touch sees its start
     * take effect. Defect caught: a fixed byte 42 (the old "2 while bound") made the Touch repeat its start about 7
     * times per second on the owner's unit. No other case sets a running or paused countdown in the snapshot. */
    p.countdown = PWR_CD_RUNNING; p.countdown_left_valid = true; p.countdown_left_s = 42;
    pwr_touch_encode_status(&p, &cfg, 20, 50, "x", f, 67);
    CHECK(pl[42] == 1 && le32(pl + 52) == 0x01020304u && le32(pl + 56) == 42);
    p.countdown = PWR_CD_PAUSED; p.countdown_left_s = 17;
    pwr_touch_encode_status(&p, &cfg, 20, 50, "x", f, 67);
    CHECK(pl[42] == 3 && le32(pl + 56) == 17);
    p = sample_power();
    CHECK(!pwr_touch_decode_frame(f, 67, &c));                                    /* Status is outbound only. */
    CHECK(pwr_touch_encode_status(&p, &cfg, 20, 50, "1.2.3.4", f, 66) == 0);
    CHECK(pwr_touch_encode_status(NULL, &cfg, 20, 50, "1", f, 67) == 0);
    CHECK(pwr_touch_encode_status(&p, NULL, 20, 50, "1", f, 67) == 0);
}

static void test_status_float_encoding_and_unavailable(void)
{
    pwr_snapshot_t p = sample_power();
    pwr_settings_t cfg = sample_settings();
    uint8_t f[67], *pl = f + 3;
    p.voltage_v = -2.0;
    pwr_touch_encode_status(&p, &cfg, 20, 50, "x", f, 67);
    CHECK(pl[20] == 0 && pl[21] == 0 && pl[22] == 0 && pl[23] == 0xC0);           /* -2.0f little-endian. */
    /* Unavailable fields encode as zero even when a stale value exists. */
    p = sample_power();
    p.voltage_ok = false; p.current_ok = false; p.power_ok = false; p.frequency_ok = false;
    pwr_touch_encode_status(&p, &cfg, 20, 50, "x", f, 67);
    CHECK(le32(pl + 20) == 0 && le32(pl + 24) == 0 && le32(pl + 28) == 0 && le32(pl + 36) == 0);
    CHECK(le32(pl + 32) != 0);                                                    /* Energy has its own validity. */
    /* Non-finite values encode as zero. */
    p = sample_power();
    p.voltage_v = NAN; p.current_a = INFINITY; p.power_w = -INFINITY; p.frequency_hz = 1e300;
    pwr_touch_encode_status(&p, &cfg, 20, 50, "x", f, 67);
    CHECK(le32(pl + 20) == 0 && le32(pl + 24) == 0 && le32(pl + 28) == 0 && le32(pl + 36) == 0);
    p = sample_power();
    p.power_w = -0.0;
    pwr_touch_encode_status(&p, &cfg, 20, 50, "x", f, 67);
    CHECK(le32(pl + 28) == 0);                                                    /* Negative zero encodes as +0. */
    /* Energy: only a valid, counting total is sent (G16: zero while the counter is unverified). */
    p = sample_power();
    p.energy_kwh_valid = false;
    pwr_touch_encode_status(&p, &cfg, 20, 50, "x", f, 67);
    CHECK(le32(pl + 32) == 0);
    p = sample_power();
    p.energy_counting = false;
    pwr_touch_encode_status(&p, &cfg, 20, 50, "x", f, 67);
    CHECK(le32(pl + 32) == 0);
    p = sample_power();
    p.energy_kwh = NAN;
    pwr_touch_encode_status(&p, &cfg, 20, 50, "x", f, 67);
    CHECK(le32(pl + 32) == 0);
}

static void test_status_ip_bounded(void)
{
    pwr_snapshot_t p = sample_power();
    pwr_settings_t cfg = sample_settings();
    uint8_t f[67], *pl = f + 3;
    int i;
    pwr_touch_encode_status(&p, &cfg, 20, 50, NULL, f, 67);
    CHECK(memcmp(pl + 1, "0.0.0.0", 8) == 0);                                     /* Down: 0.0.0.0. */
    for (i = 8; i < 20; i++) CHECK(pl[i] == 0);
    pwr_touch_encode_status(&p, &cfg, 20, 50, "", f, 67);
    CHECK(memcmp(pl + 1, "0.0.0.0", 8) == 0);
    pwr_touch_encode_status(&p, &cfg, 20, 50, "255.255.255.255", f, 67);           /* 15 characters fit with the NUL. */
    CHECK(memcmp(pl + 1, "255.255.255.255", 16) == 0 && pl[16] == 0 && pl[17] == 0);
    pwr_touch_encode_status(&p, &cfg, 20, 50, "1234567890123456", f, 67);          /* 16 characters: not bounded. */
    CHECK(memcmp(pl + 1, "0.0.0.0", 8) == 0);
    {
        char longip[200];
        memset(longip, '9', 199); longip[199] = 0;
        pwr_touch_encode_status(&p, &cfg, 20, 50, longip, f, 67);
        CHECK(memcmp(pl + 1, "0.0.0.0", 8) == 0 && pl[20] == 0 && pl[21] == 0);
    }
    pwr_touch_encode_status(&p, &cfg, 20, 50, "10.0.0.2", f, 67);
    CHECK(memcmp(pl + 1, "10.0.0.2", 9) == 0 && pl[10] == 0);
    for (i = 9; i < 20; i++) CHECK(pl[i] == 0);
}

static void test_status_limits_and_no_lockout_bits(void)
{
    pwr_snapshot_t p = sample_power(), q;
    pwr_settings_t cfg = sample_settings();
    uint8_t a[67], b[67];
    /* Bytes 48 and 49 carry the raw cmd 3 values unchanged, the switch bit included. */
    pwr_touch_encode_status(&p, &cfg, 0xFF, 0x65, "1.1.1.1", a, 67);
    CHECK(a[3 + 48] == 0xFF && a[3 + 49] == 0x65);
    /* Protection state, trips, alerts, persistence errors, and pause reasons never reach the payload. */
    cfg = sample_settings();
    pwr_touch_encode_status(&p, &cfg, 20, 50, "1.1.1.1", a, 67);
    q = p;
    q.lockout = true; q.trip_present = true; q.trip_known = true; q.trip_check = PWR_CHECK_P1;
    q.trip_value = 3000; q.alerts = 3; q.persist_ok = false; q.relay_persist_ok = false; q.ota = true;
    q.pause_reasons = 7;
    pwr_touch_encode_status(&q, &cfg, 20, 50, "1.1.1.1", b, 67);
    CHECK(memcmp(a, b, 67) == 0);
    /* Switch bytes follow the snapshot, one byte each. */
    q = p; q.relay = false; q.usb1 = false; q.usb1_follow = false; q.auto_off = false;
    pwr_touch_encode_status(&q, &cfg, 20, 50, "1.1.1.1", b, 67);
    CHECK(b[3] == 0 && b[3 + 40] == 0 && b[3 + 41] == 0 && b[3 + 43] == 0 && b[3 + 44] == 0);
}

/* ---------------------------------------------------------------- record codec and texts */

static void test_record_codec(void)
{
    pwr_touch_peer_t p = mkpeer(PEER, 11), o;
    uint8_t r[8];
    int i;
    pwr_touch_record_encode(&p, r);
    CHECK(r[0] == 1 && r[1] == 11 && memcmp(r + 2, PEER, 6) == 0);
    CHECK(pwr_touch_record_decode(r, 8, &o) && o.channel == 11 && memcmp(o.addr, PEER, 6) == 0);
    for (i = 0; i < 16; i++) {
        if (i == 0 || i > 14) {
            p.channel = (uint8_t)i;
            pwr_touch_record_encode(&p, r);
            CHECK(!pwr_touch_record_decode(r, 8, &o));                            /* Channel 0 and 15 and above. */
        }
    }
    p.channel = 14; pwr_touch_record_encode(&p, r);
    CHECK(pwr_touch_record_decode(r, 8, &o));
    p.channel = 1; pwr_touch_record_encode(&p, r);
    CHECK(pwr_touch_record_decode(r, 8, &o));
    CHECK(!pwr_touch_record_decode(r, 7, &o) && !pwr_touch_record_decode(r, 9, &o) && !pwr_touch_record_decode(r, 0, &o));
    CHECK(!pwr_touch_record_decode(NULL, 8, &o));
    r[0] = 0; CHECK(!pwr_touch_record_decode(r, 8, &o));                          /* Version 0. */
    r[0] = 2; CHECK(!pwr_touch_record_decode(r, 8, &o));                          /* Version 2. */
    r[0] = 1;
    memset(r + 2, 0, 6); CHECK(!pwr_touch_record_decode(r, 8, &o));               /* Zero address. */
    memset(r + 2, 0xFF, 6); CHECK(!pwr_touch_record_decode(r, 8, &o));            /* Broadcast. */
    memcpy(r + 2, PEER, 6); r[2] = 0x03; CHECK(!pwr_touch_record_decode(r, 8, &o)); /* Multicast bit. */
    memcpy(r + 2, PEER, 6);
    CHECK(pwr_touch_record_decode(r, 8, NULL));
}

/* Contract: the state names are the wire identifiers that the HTTP and Home Assistant documents publish, and every
 * error enum except NONE has a text. The pending-erase state is protected by the stable PWR_TOUCH_ERR_ERASE and
 * persist_ok assertions in test_erase_failure_retries_and_tombstone, not by the wording here.
 * Defect it catches: a renamed state identifier, which would break every client that matches the state, or a missing
 * error text.
 * Why no stronger test: the state name is a string on the wire with no numeric form, so no other test can observe it. */
static void test_texts(void)
{
    CHECK(strcmp(pwr_touch_state_name(PWR_TOUCH_DISABLED), "disabled") == 0);
    CHECK(strcmp(pwr_touch_state_name(PWR_TOUCH_BINDING), "binding") == 0);
    CHECK(strcmp(pwr_touch_state_name(PWR_TOUCH_HELLO), "hello") == 0);
    CHECK(strcmp(pwr_touch_state_name(PWR_TOUCH_LINKED), "linked") == 0);
    CHECK(strcmp(pwr_touch_state_name(PWR_TOUCH_LOST), "lost") == 0);
    CHECK(pwr_touch_error_text(PWR_TOUCH_ERR_NONE)[0] == 0);
    CHECK(pwr_touch_error_text(PWR_TOUCH_ERR_TRANSPORT)[0] != 0 && pwr_touch_error_text(PWR_TOUCH_ERR_PERSIST)[0] != 0);
    CHECK(pwr_touch_error_text(PWR_TOUCH_ERR_CONFLICT)[0] != 0 && pwr_touch_error_text(PWR_TOUCH_ERR_LOST)[0] != 0);
}

/* ---------------------------------------------------------------- boot and hello timeline */

static void test_boot_disabled(void)
{
    H h;
    pwr_touch_snapshot_t s;
    h_init(&h, NULL, US(5));
    CHECK(h.s.state == PWR_TOUCH_DISABLED && pwr_touch_logic_deadline(&h.s) == INT64_MAX);
    h_tick(&h, US(5));
    CHECK(fx_quiet(&h.fx) && !h.fx.net_valid && h.fx.tx_count == 0 && h.fx.generation == h.s.generation);
    h_tick(&h, US(500));
    CHECK(fx_quiet(&h.fx) && pwr_touch_logic_deadline(&h.s) == INT64_MAX);        /* No timers, no radio, ever. */
    s = snap(&h);
    CHECK(s.state == PWR_TOUCH_DISABLED && !s.have_peer && !s.have_rx && s.persist_ok &&
          s.error == PWR_TOUCH_ERR_NONE && s.wifi_channel == 0 && !s.channel_conflict);
}

static void test_boot_stored_peer_hello(void)
{
    H h;
    pwr_touch_peer_t p = mkpeer(PEER, 6);
    uint32_t gen;
    h_init(&h, &p, US(10));
    CHECK(h.s.state == PWR_TOUCH_HELLO && pwr_touch_logic_deadline(&h.s) == US(10));  /* Boot effects are due now. */
    h_tick(&h, US(10));
    CHECK(h.fx.peer.add_peer && memcmp(h.fx.peer.peer.addr, PEER, 6) == 0 && h.fx.peer.peer.channel == 6);
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_BOUND && h.fx.net.channel == 6 && !h.fx.net.reconcile_ap);
    CHECK(h.fx.tx_count == 0 && !h.fx.record.kind);                               /* No hello before the peer exists. */
    CHECK(h.fx.pause_update && h.fx.touch_lost);
    gen = h.fx.peer.generation;
    CHECK(gen == h.s.generation && pwr_touch_logic_deadline(&h.s) == INT64_MAX);
    h_tick(&h, US(11));
    CHECK(fx_quiet(&h.fx));                                                       /* Boot effects leave once. */
    h.now = US(12);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, gen);
    CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_HELLO && memcmp(h.fx.tx[0].dest, PEER, 6) == 0);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE);                                /* A stored peer is not rewritten. */
    CHECK(pwr_touch_logic_deadline(&h.s) == US(13));                              /* 1 s link-up fallback. */
    CHECK(h.s.state == PWR_TOUCH_HELLO);
}

static void test_boot_peer_install_failure_keeps_record(void)
{
    H h;
    pwr_touch_peer_t p = mkpeer(PEER, 6);
    pwr_touch_snapshot_t s;
    h_init(&h, &p, 0);
    h_tick(&h, 0);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, false, h.s.generation);
    CHECK(h.s.state == PWR_TOUCH_DISABLED && h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_RELEASE);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE && !h.fx.peer.add_peer);         /* The record stays untouched. */
    s = snap(&h);
    CHECK(s.error == PWR_TOUCH_ERR_TRANSPORT && !s.have_peer && s.persist_ok);
    h.now = US(1);
    h_simple(&h, PWR_TOUCH_EV_UNBIND);                                            /* A local unbind still erases the stored record. */
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_ERASE);
}

static void test_stale_peer_add_completion_ignored(void)
{
    H h;
    pwr_touch_peer_t p = mkpeer(PEER, 6);
    h_init(&h, &p, 0);
    h_tick(&h, 0);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.s.generation + 5);
    CHECK(fx_quiet(&h.fx) && h.fx.tx_count == 0 && !h.s.peer_ready);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.s.generation);
    CHECK(h.s.peer_ready && h.fx.tx_count == 1);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.s.generation);                    /* A repeated completion does nothing. */
    CHECK(h.fx.tx_count == 0);
}

static void test_hello_fallback_at_exactly_1s(void)
{
    H h;
    int64_t t0 = h_hello(&h, US(100));
    h_tick(&h, t0 + US(1) - 1);
    CHECK(h.fx.tx_count == 0);
    h_tick(&h, t0 + US(1));
    CHECK(h.fx.tx_count == 2 && h.fx.tx[0].kind == PWR_TOUCH_TX_LINKUP && h.fx.tx[1].kind == PWR_TOUCH_TX_KEEPALIVE);
    CHECK(h.s.state == PWR_TOUCH_HELLO);
    h_tick(&h, t0 + US(1.5));
    CHECK(h.fx.tx_count == 0);                                                    /* Link-up goes out once per round. */
}

static void test_first_poll_before_fallback(void)
{
    H h;
    pwr_touch_rx_t rx;
    int64_t t0 = h_hello(&h, US(50));
    h.now = t0 + US(0.3);
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_LINKED);
    CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_STATUS && memcmp(h.fx.tx[0].dest, PEER, 6) == 0);
    CHECK(h.fx.pause_update && !h.fx.touch_lost);                                 /* touch_lost clears on LINKED. */
    h_tick(&h, t0 + US(1));
    CHECK(h.fx.tx_count == 0);                                                    /* No link-up after linking by poll. */
    CHECK(pwr_touch_logic_deadline(&h.s) == t0 + US(5.3));                        /* Keepalive 5 s after the link was made. */
    h_tick(&h, t0 + US(5.3));
    CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_KEEPALIVE);
}

static void test_credentials_trigger_linkup(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t rec[103];
    int form;
    for (form = 0; form < 3; form++) {
        int64_t t0 = h_hello(&h, US(10));
        cred_rec(rec, "net-y", "pw-y");
        h.now = t0 + US(0.2);
        if (form == 0) rx_make(&rx, PEER, h.s.generation, 6, h.now, 4, 4, rec, 103);
        else if (form == 1) rx_make(&rx, PEER, h.s.generation, 6, h.now, 3, 5, rec, 103);
        else rx_frame(&rx, h.s.generation, h.now, 8, rec, 103);
        h_rx(&h, &rx);
        CHECK(h.fx.tx_count == 2 && h.fx.tx[0].kind == PWR_TOUCH_TX_LINKUP && h.fx.tx[1].kind == PWR_TOUCH_TX_KEEPALIVE);
        CHECK(h.fx.action.kind == PWR_TOUCH_ACT_CREDENTIALS && strcmp(h.fx.action.cred.ssid, "net-y") == 0 &&
              strcmp(h.fx.action.cred.password, "pw-y") == 0);
        CHECK(h.s.state == PWR_TOUCH_HELLO);                                      /* Credentials alone do not link. */
        CHECK(h.fx.diag.reason == (form == 2 ? PWR_TOUCH_REASON_ADMITTED : PWR_TOUCH_REASON_NONE) && h.fx.diag.data_len == 0);
        h.now = t0 + US(0.4);
        h_rx(&h, &rx);                                                            /* A repeat sends no second link-up. */
        CHECK(h.fx.tx_count == 0 && h.fx.action.kind == PWR_TOUCH_ACT_CREDENTIALS);
        h_tick(&h, t0 + US(1.2));
        CHECK(h.fx.tx_count == 0);                                                /* The fallback is satisfied. */
    }
}

static void test_hello_retries_every_5s_until_poll(void)
{
    H h;
    pwr_touch_rx_t rx;
    int i;
    int64_t t0 = h_hello(&h, US(0));
    for (i = 1; i <= 4; i++) {
        h_tick(&h, t0 + US(5.0 * i) - 1);
        CHECK(h.fx.tx_count == 0 || h.fx.tx[0].kind == PWR_TOUCH_TX_LINKUP);
        h_tick(&h, t0 + US(5.0 * i));
        CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_HELLO);       /* Hello again. */
        h_tick(&h, t0 + US(5.0 * i + 1));
        CHECK(h.fx.tx_count == 2 && h.fx.tx[0].kind == PWR_TOUCH_TX_LINKUP);       /* Link-up 1 s after each hello. */
    }
    h.now = t0 + US(21);
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_LINKED);
    h_tick(&h, t0 + US(26));
    CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_KEEPALIVE);       /* No hello after the first poll. */
}

static void test_keepalive_every_5s_and_poll_reply(void)
{
    H h;
    pwr_touch_rx_t rx;
    int i;
    int64_t t = h_linked(&h, US(0));                                              /* Poll at 0.2 s. */
    int64_t k = t + US(5);
    for (i = 0; i < 4; i++) {
        /* A poll every second keeps the link up and always gets a status reply. */
        int j;
        for (j = 1; j <= 5; j++) {
            h.now = t + US(j);
            rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0);
            h_rx(&h, &rx);
            CHECK(h.fx.tx[0].kind == PWR_TOUCH_TX_STATUS);
            if (j == 5) CHECK(h.fx.tx_count == 2 && h.fx.tx[1].kind == PWR_TOUCH_TX_KEEPALIVE); /* Keepalive due at +5 s. */
            else CHECK(h.fx.tx_count == 1);
        }
        t += US(5);
        k = t + US(5);
    }
    CHECK(h.s.state == PWR_TOUCH_LINKED);
    CHECK(pwr_touch_logic_deadline(&h.s) > h.now && k > h.now);
}

static void test_loss_boundary_exact_and_recovery(void)
{
    H h;
    pwr_touch_rx_t rx;
    pwr_touch_snapshot_t s;
    int64_t t = h_linked(&h, US(0));
    h_tick(&h, t + US(10) - 1);
    CHECK(h.s.state == PWR_TOUCH_LINKED && !h.fx.pause_update);
    CHECK(pwr_touch_logic_deadline(&h.s) <= t + US(10));
    h_tick(&h, t + US(10));
    CHECK(h.s.state == PWR_TOUCH_LOST && h.fx.pause_update && h.fx.touch_lost);
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_BOUND && h.fx.net.reconcile_ap && h.fx.net.channel == 6);
    s = snap(&h);
    CHECK(s.state == PWR_TOUCH_LOST && s.have_peer && s.error == PWR_TOUCH_ERR_LOST);  /* The peer stays. */
    h_tick(&h, t + US(11));
    CHECK(!h.fx.net_valid);                                                       /* One reconcile per loss episode. */
    h_tick(&h, t + US(20));
    CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_KEEPALIVE);       /* Keepalives continue. */
    /* Any admitted peer frame restores LINKED and clears only touch_lost. */
    h.now = t + US(21);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 8, 5, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_LINKED && h.fx.pause_update && !h.fx.touch_lost);
    CHECK(h.fx.tx_count == 0 && !h.fx.net_valid);
    /* A second episode asks again. */
    h_tick(&h, t + US(31));
    CHECK(h.s.state == PWR_TOUCH_LOST && h.fx.net_valid && h.fx.net.reconcile_ap);
    /* A poll after loss is answered. */
    h.now = t + US(32);
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_LINKED && h.fx.tx_count >= 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_STATUS);
}

static void test_late_wakes_do_not_burst(void)
{
    H h;
    int64_t t0 = h_hello(&h, US(0));
    int64_t t;
    /* HELLO: a wake 17 s late sends one hello, not three, and rearms from the wake. */
    h_tick(&h, t0 + US(17));
    CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_HELLO);
    CHECK(pwr_touch_logic_deadline(&h.s) == t0 + US(18));
    h_tick(&h, t0 + US(17.5));
    CHECK(h.fx.tx_count == 0);
    /* LINKED: a keepalive 23 s late is one keepalive. */
    t = h_linked(&h, US(100));
    {
        pwr_touch_rx_t rx;
        h.now = t + US(4);
        rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0);
        h_rx(&h, &rx);                                                            /* Keeps the link up until the late wake. */
        h_tick(&h, t + US(9.5));
        CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_KEEPALIVE && h.s.state == PWR_TOUCH_LINKED);
        h_tick(&h, t + US(9.6));
        CHECK(h.fx.tx_count == 0);
        CHECK(pwr_touch_logic_deadline(&h.s) == t + US(14));                      /* Loss (last frame +10 s) is due before the keepalive (+14.5 s). */
    }
    /* A very late wake in LINKED: one LOST transition, one keepalive, one reconcile request. */
    h_tick(&h, t + US(100));
    CHECK(h.s.state == PWR_TOUCH_LOST && h.fx.tx_count == 1 && h.fx.net_valid);
    h_tick(&h, t + US(100));
    CHECK(h.fx.tx_count == 0 && !h.fx.net_valid);
}

static void test_receive_age_uses_arrival_not_dequeue(void)
{
    H h;
    pwr_touch_rx_t rx;
    pwr_touch_snapshot_t s;
    int64_t t = h_linked(&h, US(0));
    /* A frame captured at +9.9 s is dequeued at +10.2 s: the link never went lost. */
    h.now = t + US(10.2);
    rx_frame(&rx, h.s.generation, t + US(9.9), 1, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_LINKED && !h.fx.pause_update && !h.fx.net_valid);
    CHECK(h.s.last_rx_us == t + US(9.9));
    s = snap(&h);
    CHECK(s.have_rx && s.last_rx_age_ds == 3);                                    /* 0.3 s. */
    /* Arrival in the future is clamped to the processing time. */
    h.now = t + US(11);
    rx_frame(&rx, h.s.generation, t + US(500), 1, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.last_rx_us == t + US(11));
}

static void test_snapshot_age_rounding(void)
{
    H h;
    pwr_touch_snapshot_t s;
    int64_t t = h_linked(&h, US(0));
    static const struct { int64_t age_us; uint32_t ds; } c[] = {
        {0, 0}, {49999, 0}, {50000, 1}, {149999, 1}, {150000, 2}, {1249999, 12}, {1250000, 13}, {9999999, 100}};
    size_t i;
    for (i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        h.now = t + c[i].age_us;
        s = snap(&h);
        CHECK(s.last_rx_age_ds == c[i].ds);
    }
    h.now = t - US(1);                                                            /* A clock behind the arrival never underflows. */
    s = snap(&h);
    CHECK(s.last_rx_age_ds == 0);
    /* No frame yet: no age. */
    h_hello(&h, US(0));
    s = snap(&h);
    CHECK(!s.have_rx && s.last_rx_age_ds == 0 && s.have_peer && s.channel == 6);
}

/* ---------------------------------------------------------------- commands through the link */

/* Contract: each command maps to its owner action, an accepted unknown command 6 has no action and refreshes presence,
 * and a command number above 8 is rejected without an action or a presence refresh.
 * Defect it catches: accepting cmd 9 and passing it to the owner path, which the stock parser rejects. No other test
 * mixes an accepted unknown command with a 100-byte payload and a rejected high number in the same linked session. */
static void test_commands_become_owner_actions(void)
{
    H h;
    pwr_touch_rx_t rx;
    int64_t t = h_linked(&h, US(0));
    uint8_t b[4];
    struct { uint8_t sel, val; pwr_touch_action_kind_t kind; bool on; } c2[] = {
        {0, 1, PWR_TOUCH_ACT_RELAY, true}, {0, 0, PWR_TOUCH_ACT_RELAY, false}, {1, 1, PWR_TOUCH_ACT_AUTO_OFF, true},
        {3, 1, PWR_TOUCH_ACT_USB1, true}, {3, 0, PWR_TOUCH_ACT_USB1, false}, {4, 1, PWR_TOUCH_ACT_FOLLOW, true},
        {4, 0, PWR_TOUCH_ACT_FOLLOW, false}};
    size_t i;
    pwr_touch_logic_t before;
    for (i = 0; i < sizeof(c2) / sizeof(c2[0]); i++) {
        b[0] = c2[i].sel; b[1] = c2[i].val;
        h.now = t + US(1) + (int64_t)i * 1000;
        rx_frame(&rx, h.s.generation, h.now - 300, 2, b, 2);
        h_rx(&h, &rx);
        CHECK(h.fx.action.kind == c2[i].kind && h.fx.action.on == c2[i].on);
        CHECK(h.fx.action.arrival_us == h.now - 300);                             /* The deadline base is the arrival. */
        CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_ADMITTED && h.fx.diag.cmd == 2 && h.fx.diag.data_len == 2);
        CHECK(h.fx.tx_count == 0 && h.s.state == PWR_TOUCH_LINKED);
    }
    /* Countdown control (selector 2, decoded from the stock image): 1 start or resume, 3 pause, 0 and 2 cancel, above 3 ignored. */
    {
        const struct { uint8_t v; pwr_touch_action_kind_t kind; } cd[] = {
            {1, PWR_TOUCH_ACT_CD_START}, {3, PWR_TOUCH_ACT_CD_PAUSE}, {0, PWR_TOUCH_ACT_CD_CANCEL}, {2, PWR_TOUCH_ACT_CD_CANCEL},
            {4, PWR_TOUCH_ACT_NONE}, {255, PWR_TOUCH_ACT_NONE}};
        for (size_t i = 0; i < sizeof(cd) / sizeof(cd[0]); i++) {
            b[0] = 2; b[1] = cd[i].v;
            h.now = t + US(2);
            rx_frame(&rx, h.s.generation, h.now, 2, b, 2);
            h_rx(&h, &rx);
            CHECK(h.fx.action.kind == cd[i].kind && h.s.last_rx_us == h.now && h.fx.diag.reason == PWR_TOUCH_REASON_ADMITTED);
        }
    }
    /* Cmd 3: bed 20, nozzle 50. The raw values live in RAM only and the status frame echoes them (bytes 48 and 49).
     * Contract: no owner action; the echo is 0 until cmd 3 arrives. Defect it catches: an encoder that writes a constant
     * or reads a stored setting. The settings-based encoder tests cannot cover the cmd 3 path. */
    {
        pwr_snapshot_t ep = sample_power();
        pwr_settings_t ec = sample_settings();
        uint8_t ef[67];
        pwr_touch_encode_status(&ep, &ec, h.s.bed_limit_raw, h.s.nozzle_limit_raw, "1.1.1.1", ef, 67);
        CHECK(ef[3 + 48] == 0 && ef[3 + 49] == 0);
        b[0] = 0; b[1] = 0x28;
        rx_frame(&rx, h.s.generation, h.now, 3, b, 2);
        h_rx(&h, &rx);
        CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.fx.diag.reason == PWR_TOUCH_REASON_ADMITTED);
        b[0] = 1; b[1] = 0x64;
        rx_frame(&rx, h.s.generation, h.now, 3, b, 2);
        h_rx(&h, &rx);
        CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE);
        pwr_touch_encode_status(&ep, &ec, h.s.bed_limit_raw, h.s.nozzle_limit_raw, "1.1.1.1", ef, 67);
        CHECK(ef[3 + 48] == 0x28 && ef[3 + 49] == 0x64);
    }
    /* Contract: cmd 3 with the switch bit (bit 0) set is echoed with the bit set, and a later value with the bit clear
     * is echoed clear. Defect it catches: dropping bit 0, which made both Touch switches next to the bed and nozzle
     * temperature fall back to off on the owner's Touch (2026-11-15). The echo test above uses bit-clear values only. */
    {
        pwr_snapshot_t ep = sample_power();
        pwr_settings_t ec = sample_settings();
        uint8_t ef[67];
        b[0] = 0; b[1] = 0x29;
        h.now = t + US(3);
        rx_frame(&rx, h.s.generation, h.now, 3, b, 2);
        h_rx(&h, &rx);
        CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.s.bed_limit_raw == 0x29 && h.s.last_rx_us == h.now);
        b[0] = 1; b[1] = 0x65;
        rx_frame(&rx, h.s.generation, h.now, 3, b, 2);
        h_rx(&h, &rx);
        CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.s.nozzle_limit_raw == 0x65 && h.fx.diag.reason == PWR_TOUCH_REASON_ADMITTED);
        pwr_touch_encode_status(&ep, &ec, h.s.bed_limit_raw, h.s.nozzle_limit_raw, "1.1.1.1", ef, 67);
        CHECK(ef[3 + 48] == 0x29 && ef[3 + 49] == 0x65);
        b[0] = 1; b[1] = 0x64;
        rx_frame(&rx, h.s.generation, h.now, 3, b, 2);
        h_rx(&h, &rx);
        pwr_touch_encode_status(&ep, &ec, h.s.bed_limit_raw, h.s.nozzle_limit_raw, "1.1.1.1", ef, 67);
        CHECK(ef[3 + 49] == 0x64);
    }
    /* Cmd 4 duration, never a countdown start. */
    b[0] = 0x78; b[1] = b[2] = b[3] = 0;
    rx_frame(&rx, h.s.generation, h.now, 4, b, 4);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_DURATION && h.fx.action.seconds == 120);
    /* Cmd 5 resets energy and does not unbind. */
    before = h.s;
    rx_frame(&rx, h.s.generation, h.now, 5, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_ENERGY_RESET && h.s.state == PWR_TOUCH_LINKED && h.s.have_peer);
    CHECK(h.fx.peer.remove_count == 0 && h.fx.record.kind == PWR_TOUCH_REC_NONE && !h.fx.net_valid && h.fx.tx_count == 0);
    CHECK(h.s.generation == before.generation);
    /* Unknown command: refreshes presence, never an action. */
    h.now = t + US(4);
    rx_frame(&rx, h.s.generation, h.now, 6, b, 3);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.fx.diag.reason == PWR_TOUCH_REASON_ADMITTED && h.s.last_rx_us == h.now);
    CHECK(h.fx.diag.data_len == 3);
    /* A command number above 8 is rejected: no action and no presence refresh. */
    {
        uint8_t big[100];
        int64_t rx_before = h.s.last_rx_us;
        memset(big, 0x42, sizeof(big));
        rx_frame(&rx, h.s.generation, h.now, 9, big, 100);
        h_rx(&h, &rx);
        CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.fx.diag.reason == PWR_TOUCH_REASON_UNKNOWN_CMD);
        CHECK(h.fx.tx_count == 0 && h.s.last_rx_us == rx_before && h.s.state == PWR_TOUCH_LINKED);
    }
    /* Diagnostic copies at most 16 bytes of an admitted unknown command. */
    {
        uint8_t big[100];
        memset(big, 0x42, sizeof(big));
        rx_frame(&rx, h.s.generation, h.now, 6, big, 100);
        h_rx(&h, &rx);
        CHECK(h.fx.diag.data_len == 16 && h.fx.diag.declared_len == 100);
    }
}

static void test_commands_in_hello_and_lost(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t b[2] = {0, 1};
    int64_t t0 = h_hello(&h, US(0));
    h.now = t0 + US(0.1);
    rx_frame(&rx, h.s.generation, h.now, 2, b, 2);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_RELAY && h.s.state == PWR_TOUCH_HELLO);  /* Only a poll links. */
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 8, 5, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_HELLO && h.s.has_rx);                              /* A keepalive refreshes presence only. */
    t0 = h_linked(&h, US(100));
    h_tick(&h, t0 + US(10));
    CHECK(h.s.state == PWR_TOUCH_LOST);
    h.now = t0 + US(11);
    rx_frame(&rx, h.s.generation, h.now, 2, b, 2);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_LINKED && h.fx.action.kind == PWR_TOUCH_ACT_RELAY && !h.fx.touch_lost && h.fx.pause_update);
}

/* ---------------------------------------------------------------- binding */

/* Contract: a bind start opens the window, requests the first legal channel, pauses the Touch countdown, and fixes
 * the window end at 10 s plus 13 dwells of the literal 15 s each (205 s); a repeated start changes nothing.
 * Defect it catches: a window that restarts the deadline on every start, starts advertising before the channel is
 * acknowledged, or uses a dwell other than the documented 15 s.
 * Why no stronger test: the generated bind cycle tests one prompt cycle, but this test pins the absolute window end
 * and the no-op repeat, which that cycle does not cover. */
static void test_bind_start_effects_and_idempotence(void)
{
    H h;
    int64_t deadline;
    uint32_t gen;
    h_init(&h, NULL, US(10));
    h_net(&h, net_legal(0, false, false, 0));
    h.now = US(10);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    CHECK(h.s.state == PWR_TOUCH_BINDING && h.fx.peer.add_broadcast && h.fx.peer.generation == h.s.generation);
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_BIND && h.fx.net.channel == 1);
    CHECK(h.fx.pause_update && h.fx.touch_lost);                                  /* Pause the Touch countdown. */
    CHECK(h.fx.tx_count == 0);                                                    /* No advertisement before the ack. */
    CHECK(h.s.bind_deadline_us == US(10) + 13 * 15000000);                         /* 13 legal channels, 15 s each: 195 s. */
    deadline = h.s.bind_deadline_us;
    gen = h.s.generation;
    h.now = US(20);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);                                        /* Repeated start: no effect, no extension. */
    CHECK(fx_quiet(&h.fx) && h.s.bind_deadline_us == deadline && h.s.generation == gen && !h.fx.net_valid);
}

static void test_bind_waits_for_legal_list(void)
{
    H h;
    h_init(&h, NULL, 0);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);                                        /* No list yet. */
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_BIND && h.fx.net.channel == 0 && h.s.bind_phase == 0);
    h_tick(&h, US(10));
    CHECK(!h.fx.net_valid);                                                       /* No stepping without a list. */
    h.now = US(11);
    h_net(&h, net_legal(h.s.net_gen, true, true, 0));
    CHECK(h.fx.net_valid && h.fx.net.channel == 1 && h.s.bind_phase == 1);
}

/* Dwell order of 13 legal channels: 1, 6, 11, then the rest ascending. */
static const uint8_t k_order13[13] = {1, 6, 11, 2, 3, 4, 5, 7, 8, 9, 10, 12, 13};

/* Justification. Invariant: stepping visits the channels in the order 1, 6, 11, then the other legal channels ascending,
 * stays 15 s on each acknowledged channel, and advertises every 2 s inside the dwell, starting at the acknowledgement
 * (8 advertisements per dwell, none before the acknowledgement). Defect it catches: the bench failure, where a 3 s dwell
 * left the radio before a human could accept the prompt, or an advertisement schedule that drifts or bursts.
 * Why no stronger test exists: the earlier version of this test pinned the 3 s dwell with one advertisement. */
static void test_bind_dwell_ack_advert_and_cycle(void)
{
    H h;
    int i, k, adverts = 0;
    int64_t t = US(0);
    h_bind(&h, t);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    CHECK(h.fx.tx_count == 0);                                                    /* Broadcast ready, still no ack: no advert. */
    CHECK(h.s.net.legal_count == 13);
    for (i = 0; i < 12; i++) {                                                    /* The 13th dwell is cut by the 195 s window. */
        uint8_t want = k_order13[i];
        CHECK(h.s.dwell_ch == want && h.s.bind_phase == 1);
        h.now = t + US(0.2);
        h_ack(&h, want);                                                          /* Manager acknowledges the channel. */
        CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_ADVERT && memcmp(h.fx.tx[0].dest, BCAST, 6) == 0);
        adverts += h.fx.tx_count;
        t = h.now;
        for (k = 1; k <= 7; k++) {
            h_tick(&h, t + US(2 * k) - 1);
            CHECK(h.fx.tx_count == 0 && !h.fx.net_valid);                         /* Not due yet. */
            h_tick(&h, t + US(2 * k));
            CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_ADVERT && !h.fx.net_valid); /* Every 2 s. */
            adverts += h.fx.tx_count;
        }
        h_tick(&h, t + US(15) - 1);
        CHECK(h.fx.tx_count == 0 && !h.fx.net_valid);                             /* 15 s of acknowledged dwell. */
        h_tick(&h, t + US(15));
        CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_BIND && h.fx.net.channel == k_order13[i + 1]);
        CHECK(h.fx.tx_count == 0);                                                /* No advert for an unacknowledged channel. */
        t = h.now;
    }
    CHECK(adverts == 12 * 8);                                                     /* 8 advertisements per acknowledged dwell. */
}

/* A late wake sends one advertisement, not a burst for every missed period. */
static void test_bind_advert_late_wake_is_single(void)
{
    H h;
    h_bind(&h, 0);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h.now = US(0.1);
    h_ack(&h, 1);
    CHECK(h.fx.tx_count == 1);
    h_tick(&h, US(9));
    CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_ADVERT);
    h_tick(&h, US(9) + 1);
    CHECK(h.fx.tx_count == 0);
    h_tick(&h, US(11));
    CHECK(h.fx.tx_count == 1);                                                    /* Next one 2 s after the late one. */
    CHECK(pwr_touch_logic_deadline(&h.s) == US(13));
}

static void test_bind_advert_waits_for_broadcast_peer(void)
{
    H h;
    h_bind(&h, 0);
    h.now = US(0.1);
    h_ack(&h, 1);
    CHECK(h.fx.tx_count == 0 && h.s.bind_phase == 2);                             /* Acknowledged but no broadcast peer yet. */
    h.now = US(0.2);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_ADVERT);          /* Sent when the peer exists. */
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    CHECK(h.fx.tx_count == 0);                                                    /* One advertisement per dwell. */
}

static void test_bind_stale_ack_and_no_step_without_ack(void)
{
    H h;
    h_bind(&h, 0);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h.now = US(0.1);
    h_net(&h, net_legal(h.s.net_gen - 1, true, true, 1));                          /* Ack of an older request. */
    CHECK(h.fx.tx_count == 0 && h.s.bind_phase == 1);
    h_net(&h, net_legal(h.s.net_gen, false, true, 1));                             /* Not ready yet. */
    CHECK(h.fx.tx_count == 0 && h.s.bind_phase == 1);
    h_net(&h, net_legal(h.s.net_gen, true, true, 2));                              /* Ready, but another channel. */
    CHECK(h.fx.tx_count == 0 && h.s.bind_phase == 3);                             /* Treated as a failed set. */
    /* Without any ack the dwell never advances, however late. */
    h_bind(&h, 0);
    h_tick(&h, US(10));
    h_tick(&h, US(100));
    CHECK(h.s.dwell_ch == 1 && !h.fx.net_valid && h.s.state == PWR_TOUCH_BINDING);
    CHECK(pwr_touch_logic_deadline(&h.s) == US(195));                             /* Only the window end is due. */
}

/* Justification (fixture change). Invariant: a failed channel set skips to the next legal channel after 1 s without any
 * advertisement. The failure status now has the shape that pd_netpol_mgr_channel_result() really reports (ready false,
 * channel_ok false), because the earlier ready-true fixture could never occur with the real manager and hid the stall
 * that test_bind_dwell_failure_with_real_manager_result covers end to end. This test stays as the minimal logic-only case. */
static void test_bind_dwell_set_failure(void)
{
    H h;
    h_bind(&h, 0);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h.now = US(0.5);
    h_net(&h, net_legal(h.s.net_gen, false, false, 0));                            /* The channel set failed: the real manager shape is ready false. */
    CHECK(h.fx.tx_count == 0 && h.s.bind_phase == 3);                             /* No advertisement on a failed channel. */
    h_tick(&h, US(1.4));
    CHECK(!h.fx.net_valid);
    h_tick(&h, US(1.5));
    CHECK(h.fx.net_valid && h.fx.net.channel == 6 && h.s.bind_phase == 1);        /* Skip to the next channel in the order after 1 s. */
    CHECK(h.s.state == PWR_TOUCH_BINDING);
}

static void test_bind_timeout_step_window_195s(void)
{
    H h;
    pwr_touch_rx_t rx;
    pwr_touch_snapshot_t s;
    h_bind(&h, US(5));
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h_tick(&h, US(200) - 1);
    CHECK(h.s.state == PWR_TOUCH_BINDING);
    h_tick(&h, US(200));
    CHECK(h.s.state == PWR_TOUCH_DISABLED && h.fx.peer.remove_broadcast && h.fx.net_valid &&
          h.fx.net.mode == PWR_TOUCH_NET_RELEASE);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE && h.fx.peer.remove_count == 0 && !h.fx.peer.add_peer);
    CHECK(pwr_touch_logic_deadline(&h.s) == INT64_MAX);                           /* No automatic rediscovery. */
    s = snap(&h);
    CHECK(s.state == PWR_TOUCH_DISABLED && s.persist_ok && s.error == PWR_TOUCH_ERR_NONE);
    h_tick(&h, US(500));
    CHECK(fx_quiet(&h.fx));
    /* A reply after the window ended is rejected without effects. */
    rx_make(&rx, PEER, h.s.generation, 6, US(201), 0, 1, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_DISABLED && h.fx.diag.reason != PWR_TOUCH_REASON_NONE);
    /* A reply captured before the deadline but handled after it is rejected by arrival time at the boundary. */
    h_bind(&h, US(0));
    h.now = US(195);
    rx_make(&rx, PEER, h.s.generation, 6, US(195), 0, 1, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_DISABLED);                                       /* Timeout ran; arrival >= deadline. */
    h_bind(&h, US(0));
    h.now = US(195);
    rx_make(&rx, PEER, h.s.generation, 6, US(194.9), 0, 1, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_HELLO && h.s.cand_pending);                      /* Captured in time: it wins. */
}

static void test_bind_reply_accept_and_commit(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint32_t gen_before;
    pwr_touch_snapshot_t s;
    h_bind(&h, US(0));
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h_ack(&h, 1);
    gen_before = h.s.generation;
    h.now = US(0.5);
    rx_make(&rx, PEER, h.s.generation, 1, h.now, 0, 1, NULL, 0);
    memcpy(rx.destination, BCAST, 6);                                             /* The transport destination can be broadcast. */
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_HELLO && h.s.generation == gen_before + 1);
    CHECK(h.fx.peer.remove_broadcast && h.fx.peer.add_peer && memcmp(h.fx.peer.peer.addr, PEER, 6) == 0 &&
          h.fx.peer.peer.channel == 1 && h.fx.peer.generation == h.s.generation);
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_BOUND && h.fx.net.channel == 1);
    CHECK(h.fx.tx_count == 0 && h.fx.record.kind == PWR_TOUCH_REC_NONE);          /* Handshake and record wait for the install. */
    CHECK(h.s.bind_deadline_us == 0 && pwr_touch_logic_deadline(&h.s) == INT64_MAX);  /* Stepping stopped. */
    h.now = US(0.6);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.s.generation);
    CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_HELLO);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_WRITE && memcmp(h.fx.record.peer.addr, PEER, 6) == 0 && h.fx.record.peer.channel == 1);
    s = snap(&h);
    CHECK(!s.persist_ok && s.error == PWR_TOUCH_ERR_PERSIST);                      /* Not durable before the commit. */
    h_done(&h, PWR_TOUCH_DONE_RECORD, true, h.fx.record.generation);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE);
    h_done(&h, PWR_TOUCH_DONE_RECORD, true, 1);
    s = snap(&h);
    CHECK(s.persist_ok && s.error == PWR_TOUCH_ERR_NONE && s.have_peer && s.channel == 1);
}

static void test_bind_commit_failure_retries(void)
{
    H h;
    uint32_t rg;
    pwr_touch_snapshot_t s;
    h_bind(&h, US(0));
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h_ack(&h, 4);
    {
        pwr_touch_rx_t rx;
        h.now = US(1);
        rx_make(&rx, PEER, h.s.generation, 4, h.now, 0, 1, NULL, 0);
        h_rx(&h, &rx);
    }
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.s.generation);
    rg = h.fx.record.generation;
    h.now = US(2);
    h_done(&h, PWR_TOUCH_DONE_RECORD, false, rg);
    s = snap(&h);
    CHECK(!s.persist_ok && s.error == PWR_TOUCH_ERR_PERSIST && s.have_peer && s.state == PWR_TOUCH_HELLO);  /* Live this boot. */
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE);
    CHECK(h.s.rec_retry_us == US(7));                                             /* Retry 5 s after the failure. */
    h_tick(&h, US(7) - 1);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE);
    h_tick(&h, US(7));
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_WRITE && h.fx.record.generation == rg && memcmp(h.fx.record.peer.addr, PEER, 6) == 0);
    h_tick(&h, US(7.5));
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE);                                /* In flight: no duplicate attempt. */
    h.now = US(8);
    h_done(&h, PWR_TOUCH_DONE_RECORD, false, rg);
    h_tick(&h, US(13));
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_WRITE);                               /* Retries every 5 s. */
    h.now = US(13.1);
    h_done(&h, PWR_TOUCH_DONE_RECORD, true, rg);
    s = snap(&h);
    CHECK(s.persist_ok && s.error == PWR_TOUCH_ERR_NONE);
    h_tick(&h, US(100));
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE);
}

static void test_reply_rejections_leave_state_untouched(void)
{
    H h;
    pwr_touch_rx_t rx;
    pwr_touch_logic_t before;
    int i;
    h_bind(&h, US(0));
    h_ack(&h, 1);
    h.now = US(1);
    for (i = 0; i < 12; i++) {
        rx_make(&rx, PEER, h.s.generation, 3, US(1), 0, 1, NULL, 0);
        switch (i) {
        case 0: rx.generation = h.s.generation - 1; break;                         /* Stale generation. */
        case 1: rx.generation = h.s.generation + 1; break;
        case 2: rx.channel = 0; break;                                              /* Channel metadata not legal. */
        case 3: rx.channel = 14; break;                                             /* Not in the country list. */
        case 4: memset(rx.source, 0, 6); break;                                     /* Zero source. */
        case 5: memset(rx.source, 0xFF, 6); break;                                  /* Broadcast source. */
        case 6: rx.source[0] = 0x03; break;                                         /* Multicast source. */
        case 7: rx.data[2] = 0xE1; break;                                           /* Wrong magic. */
        case 8: memcpy(rx.data + 5, PEER, 6); break;                                /* Envelope destination is not us. */
        case 9: memcpy(rx.destination, PEER, 6); break;                             /* Transport destination is not us. */
        case 10: rx.data[1] = 5; break;                                              /* State 5, not a bind reply. */
        default: rx.data[11] = 1; rx.data[12] = 0; rx.length = 13; break;            /* A body is not allowed. */
        }
        before = h.s;
        h_rx(&h, &rx);
        CHECK(memcmp(&before, &h.s, sizeof(before)) == 0);
        CHECK(fx_quiet(&h.fx) && h.fx.diag.reason != PWR_TOUCH_REASON_NONE && h.fx.generation == h.s.generation);
    }
    /* While binding, an encrypted-link frame from any peer is not admitted. */
    {
        uint8_t b[1] = {0};
        (void)b;
        rx_frame(&rx, h.s.generation, US(1), 1, NULL, 0);
        before = h.s;
        h_rx(&h, &rx);
        CHECK(memcmp(&before, &h.s, sizeof(before)) == 0 && h.fx.tx_count == 0);
    }
}

static void test_delayed_old_channel_reply_wins_pending_step(void)
{
    H h;
    pwr_touch_rx_t rx;
    h_bind(&h, US(0));
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h.now = US(0.2);
    h_ack(&h, 1);
    h_tick(&h, US(15.2));                                                         /* Step to channel 6: not acknowledged yet. */
    CHECK(h.s.bind_phase == 1 && h.s.dwell_ch == 6);
    h.now = US(15.4);
    rx_make(&rx, PEER, h.s.generation, 1, US(15.1), 0, 1, NULL, 0);                /* Captured on channel 1 during the old dwell. */
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_HELLO && h.s.peer.channel == 1);                 /* The recorded channel, not the radio's. */
    CHECK(h.fx.net.mode == PWR_TOUCH_NET_BOUND && h.fx.net.channel == 1);
}

static void test_stale_generation_after_new_session(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint32_t old;
    pwr_touch_logic_t before;
    h_bind(&h, US(0));
    old = h.s.generation;
    h_tick(&h, US(195));                                                          /* The first window times out. */
    CHECK(h.s.generation == old + 1 && h.s.state == PWR_TOUCH_DISABLED);
    h.now = US(196);
    h_net(&h, net_legal(0, false, false, 0));
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    h_ack(&h, 1);
    rx_make(&rx, PEER, old, 1, h.now, 0, 1, NULL, 0);                              /* A reply stamped by the first window. */
    before = h.s;
    h_rx(&h, &rx);
    CHECK(memcmp(&before, &h.s, sizeof(before)) == 0 && h.fx.diag.reason == PWR_TOUCH_REASON_GENERATION);
    rx_make(&rx, PEER, h.s.generation, 1, h.now, 0, 1, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_HELLO);
}

static void test_replacement_timeout_restores_old_peer(void)
{
    H h;
    int64_t t = h_linked(&h, US(0));
    uint8_t g;
    pwr_touch_snapshot_t s;
    (void)g;
    h.now = t + US(1);
    h_net(&h, net_legal(0, false, false, 0));
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    CHECK(h.s.state == PWR_TOUCH_BINDING && h.fx.pause_update && h.fx.touch_lost && h.fx.peer.add_broadcast);
    CHECK(h.fx.peer.remove_count == 1 && memcmp(h.fx.peer.remove[0], PEER, 6) == 0 && !h.s.peer_ready); /* Encrypted peer removed. */
    s = snap(&h);
    CHECK(s.have_peer && memcmp(s.peer, PEER, 6) == 0 && s.channel == 6);          /* The prior peer stays selected. */
    h_tick(&h, t + US(30));
    CHECK(h.fx.tx_count == 0);                                                    /* No keepalive or hello to the old peer while stepping. */
    h_tick(&h, t + US(197));
    CHECK(h.s.state == PWR_TOUCH_HELLO && h.s.have_peer && memcmp(h.s.peer.addr, PEER, 6) == 0);
    CHECK(h.fx.peer.remove_broadcast && h.fx.peer.add_peer && memcmp(h.fx.peer.peer.addr, PEER, 6) == 0 && h.fx.tx_count == 0);
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_BOUND && h.fx.net.channel == 6);
    h.now = t + US(197.1);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.fx.peer.generation);                /* The hello follows the install. */
    CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_HELLO && h.s.peer_ready);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE);                                /* The saved record is not changed. */
    s = snap(&h);
    CHECK(s.persist_ok && !s.have_rx);
}

/* Justification. Invariant: while a bind window waits for a plaintext reply, no encrypted peer is installed. A remote
 * unbind removes the peer (effect emitted in the same record as the unbind), the next bind adds the broadcast peer with no
 * peer to remove and no selected peer; a replacement bind of a linked Touch removes the encrypted peer in the same effects
 * record as the broadcast add (the adapter applies removals first), and a window that ends without a reply installs it
 * again before the hello. Defect it catches: ESP-NOW dropping the Touch's plaintext bind reply because an encrypted entry
 * for its address was still installed (bench: two accepts, no reply seen), and a timeout that assumes the old peer survived.
 * Why no stronger test exists: no earlier test followed a remote unbind with a bind or checked the peer table effects. */
static void test_unbind_then_bind_leaves_no_encrypted_peer(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t body[2] = {0x5A, 0xA5};
    int64_t t = h_linked(&h, US(0));
    /* Remote unbind from the linked Touch. */
    h.now = t + US(1);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 4, 5, body, 2);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_DISABLED && !h.s.have_peer && !h.s.peer_ready);
    CHECK(h.fx.peer.remove_count == 1 && memcmp(h.fx.peer.remove[0], PEER, 6) == 0 && h.fx.tx_count == 0);
    /* The next bind: broadcast peer only, nothing encrypted to remove or to keep. */
    h.now = t + US(2);
    h_net(&h, net_legal(0, false, false, 0));
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    CHECK(h.s.state == PWR_TOUCH_BINDING && h.fx.peer.add_broadcast && h.fx.peer.remove_count == 0 && !h.fx.peer.add_peer);
    CHECK(!h.s.have_peer && !h.s.peer_ready);
    /* A bind of a linked Touch (replacement): the encrypted peer goes away with the broadcast add. */
    t = h_linked(&h, US(100));
    h.now = t + US(1);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    CHECK(h.fx.peer.add_broadcast && h.fx.peer.remove_count == 1 && memcmp(h.fx.peer.remove[0], PEER, 6) == 0);
    CHECK(h.s.have_peer && !h.s.peer_ready);                                      /* Still the selected peer for restoration. */
    /* The Touch's plaintext reply from that same address is accepted. */
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h_ack(&h, 1);
    h.now = t + US(3);
    rx_make(&rx, PEER, h.s.generation, 1, h.now, 0, 1, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_HELLO && h.fx.peer.add_peer && memcmp(h.fx.peer.peer.addr, PEER, 6) == 0);
}

static void test_replacement_accept_removes_old_peer_after_install(void)
{
    H h;
    pwr_touch_rx_t rx;
    int64_t t = h_linked(&h, US(0));
    h.now = t + US(1);
    h_net(&h, net_legal(0, false, false, 0));
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h_ack(&h, 9);
    h.now = t + US(2);
    rx_make(&rx, PEER2, h.s.generation, 9, h.now, 0, 1, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_HELLO && memcmp(h.s.peer.addr, PEER2, 6) == 0 && h.fx.peer.remove_count == 0);
    CHECK(memcmp(h.s.prev.addr, PEER, 6) == 0);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.s.generation);
    CHECK(h.fx.peer.remove_count == 1 && memcmp(h.fx.peer.remove[0], PEER, 6) == 0);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_WRITE && memcmp(h.fx.record.peer.addr, PEER2, 6) == 0);
    /* The same Touch re-paired: the old entry is not removed. */
    t = h_linked(&h, US(100));
    h.now = t + US(1);
    h_net(&h, net_legal(0, false, false, 0));
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h_ack(&h, 6);
    h.now = t + US(2);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 0, 1, NULL, 0);
    h_rx(&h, &rx);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.s.generation);
    CHECK(h.fx.peer.remove_count == 0 && h.fx.record.kind == PWR_TOUCH_REC_WRITE);
}

static void test_candidate_install_failure_restores(void)
{
    H h;
    pwr_touch_rx_t rx;
    pwr_touch_snapshot_t s;
    /* With an old peer. */
    int64_t t = h_linked(&h, US(0));
    h.now = t + US(1);
    h_net(&h, net_legal(0, false, false, 0));
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h_ack(&h, 9);
    rx_make(&rx, PEER2, h.s.generation, 9, h.now, 0, 1, NULL, 0);
    h_rx(&h, &rx);
    h.now = t + US(2);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, false, h.s.generation);
    CHECK(h.s.state == PWR_TOUCH_HELLO && memcmp(h.s.peer.addr, PEER, 6) == 0 && h.s.peer.channel == 6);
    /* The old peer was removed when the window opened, so it is installed again; no hello before that install. */
    CHECK(h.fx.tx_count == 0 && h.fx.peer.add_peer && memcmp(h.fx.peer.peer.addr, PEER, 6) == 0 && !h.s.peer_ready);
    CHECK(h.fx.peer.generation == h.s.generation);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE && h.fx.peer.remove_count == 1 && memcmp(h.fx.peer.remove[0], PEER2, 6) == 0);
    s = snap(&h);
    CHECK(s.error == PWR_TOUCH_ERR_TRANSPORT && s.persist_ok);                    /* The candidate failure is reported meanwhile. */
    {
        uint32_t add_gen = h.fx.peer.generation;
        h.now = t + US(2.1);
        h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, add_gen - 1);                      /* A stale completion is ignored. */
        CHECK(h.fx.tx_count == 0 && !h.s.peer_ready);
        h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, add_gen);
        CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_HELLO && memcmp(h.fx.tx[0].dest, PEER, 6) == 0 && h.s.peer_ready);
    }
    s = snap(&h);
    CHECK(s.error == PWR_TOUCH_ERR_NONE && s.persist_ok);                         /* The reinstall of the old peer succeeded. */
    /* Without one. */
    h_bind(&h, US(0));
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h_ack(&h, 2);
    h.now = US(1);
    rx_make(&rx, PEER2, h.s.generation, 2, h.now, 0, 1, NULL, 0);
    h_rx(&h, &rx);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, false, h.s.generation);
    CHECK(h.s.state == PWR_TOUCH_DISABLED && !h.s.have_peer && h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_RELEASE);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE);
    s = snap(&h);
    CHECK(s.error == PWR_TOUCH_ERR_TRANSPORT && !s.have_peer);
}

static void test_broadcast_install_failure_aborts_bind(void)
{
    H h;
    pwr_touch_snapshot_t s;
    h_bind(&h, US(0));
    h.now = US(0.1);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, false, h.s.generation);
    CHECK(h.s.state == PWR_TOUCH_DISABLED && h.fx.peer.remove_broadcast && h.fx.net.mode == PWR_TOUCH_NET_RELEASE);
    s = snap(&h);
    CHECK(s.error == PWR_TOUCH_ERR_TRANSPORT);
    /* A stale broadcast completion after the window ended is ignored. */
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, 1);
    CHECK(fx_quiet(&h.fx) && h.fx.tx_count == 0);
}

/* ---------------------------------------------------------------- unbind */

static void test_local_unbind_from_linked(void)
{
    H h;
    pwr_touch_snapshot_t s;
    uint32_t gen, rg;
    int64_t t = h_linked(&h, US(0));
    gen = h.s.generation;
    h.now = t + US(1);
    h_simple(&h, PWR_TOUCH_EV_UNBIND);
    CHECK(h.s.state == PWR_TOUCH_DISABLED && h.s.generation == gen + 1);
    CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_UNBIND && memcmp(h.fx.tx[0].dest, PEER, 6) == 0);  /* Once, before removal. */
    CHECK(h.fx.peer.remove_count == 1 && memcmp(h.fx.peer.remove[0], PEER, 6) == 0);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_ERASE);
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_RELEASE);
    CHECK(h.fx.pause_update && h.fx.touch_lost);                                  /* Unbind holds the Touch countdown. */
    rg = h.fx.record.generation;
    s = snap(&h);
    CHECK(!s.have_peer && !s.persist_ok && s.error == PWR_TOUCH_ERR_ERASE && s.state == PWR_TOUCH_DISABLED);
    /* Repeated unbind while the erase is pending: idempotent. */
    h_simple(&h, PWR_TOUCH_EV_UNBIND);
    CHECK(fx_quiet(&h.fx) && h.fx.tx_count == 0 && h.fx.record.kind == PWR_TOUCH_REC_NONE && !h.fx.net_valid);
    h_done(&h, PWR_TOUCH_DONE_RECORD, true, rg);
    s = snap(&h);
    CHECK(s.persist_ok && s.error == PWR_TOUCH_ERR_NONE);
    h_simple(&h, PWR_TOUCH_EV_UNBIND);                                            /* Durably absent: still nothing. */
    CHECK(fx_quiet(&h.fx) && h.fx.tx_count == 0 && !h.fx.net_valid);
    CHECK(pwr_touch_logic_deadline(&h.s) == INT64_MAX);
    /* Late frames of the old session are rejected. */
    {
        pwr_touch_rx_t rx;
        rx_frame(&rx, gen, h.now, 1, NULL, 0);
        h_rx(&h, &rx);
        CHECK(h.fx.tx_count == 0 && h.fx.diag.reason == PWR_TOUCH_REASON_STATE);
    }
}

/* Contract: pwr_touch_unbind() is best effort. The adapter sends one unbind message, and when esp_now_send() fails it
 * still removes the peer and erases the stored record, so a dead send cannot leave the Touch bound.
 * Defect it catches: an adapter that treats a failed send as a failed unbind and keeps the peer or skips the erase.
 * The pure-logic test cannot see this because it never calls a transport.
 * Why no stronger test: the real ESP-NOW driver needs a device. This test compiles the shipped pwr_touch.c and stubs
 * only the driver, clock, NVS, and owner seams, so the decision under test is the product code. */
static void test_unbind_send_failure_is_best_effort(void)
{
    static const uint8_t record[8] = {1, 6, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02}; /* Version 1, channel 6, PEER. */
    pwr_touch_owner_fx_t fx;
    pwr_touch_snapshot_t s;
    int sent_before;

    fake_now_us = 1000000;
    fake_espnow_send_err = ESP_FAIL;                          /* Every send from here on fails. */
    fake_espnow_sent = 0;
    fake_espnow_deleted = 0;
    fake_nvs_erased = 0;
    fake_nvs_seed(record, sizeof(record));

    CHECK(pwr_touch_start(false) == ESP_OK);
    CHECK(pwr_touch_running());
    sent_before = fake_espnow_sent;                          /* The boot hello was attempted. */
    fake_now_us = 1000001;

    CHECK(pwr_touch_unbind(fake_now_us, &fx) == PWR_TOUCH_CMD_OK);
    CHECK(fake_espnow_sent == sent_before + 1);              /* The unbind message went through the failing driver. */
    CHECK(fake_nvs_erased == 1);                             /* The record erase still ran. */
    CHECK(fake_espnow_deleted == 1);                         /* The peer removal still ran. */
    CHECK(fx.publish);                                       /* The owner was told to publish the unbound state. */
    pwr_touch_snapshot(&s, fake_now_us);
    CHECK(s.state == PWR_TOUCH_DISABLED && !s.have_peer && s.persist_ok && s.error == PWR_TOUCH_ERR_NONE);
    fake_espnow_send_err = ESP_OK;                           /* Restore the driver stub for any later test. */
}

static void test_erase_failure_retries_and_tombstone(void)
{
    H h;
    pwr_touch_snapshot_t s;
    uint32_t rg;
    int64_t t = h_linked(&h, US(0));
    h.now = t + US(1);
    h_simple(&h, PWR_TOUCH_EV_UNBIND);
    rg = h.fx.record.generation;
    h.now = t + US(2);
    h_done(&h, PWR_TOUCH_DONE_RECORD, false, rg);
    s = snap(&h);
    CHECK(s.state == PWR_TOUCH_DISABLED && !s.have_peer && !s.persist_ok && s.error == PWR_TOUCH_ERR_ERASE);
    CHECK(pwr_touch_logic_deadline(&h.s) == t + US(7));
    h_tick(&h, t + US(7) - 1);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE);
    h_tick(&h, t + US(7));
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_ERASE && h.fx.record.generation == rg);
    h.now = t + US(7.1);
    h_done(&h, PWR_TOUCH_DONE_RECORD, false, rg);
    h_tick(&h, t + US(12.1));
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_ERASE);
    h.now = t + US(12.2);
    h_done(&h, PWR_TOUCH_DONE_RECORD, true, rg);
    s = snap(&h);
    CHECK(s.persist_ok && s.error == PWR_TOUCH_ERR_NONE);
    h_tick(&h, t + US(100));
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE);
}

static void test_new_bind_cancels_stale_erase(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint32_t old_rg, new_rg;
    int64_t t = h_linked(&h, US(0));
    h.now = t + US(1);
    h_simple(&h, PWR_TOUCH_EV_UNBIND);
    old_rg = h.fx.record.generation;
    h_done(&h, PWR_TOUCH_DONE_RECORD, false, old_rg);                              /* Erase failed: tombstone pending. */
    h.now = t + US(2);
    h_net(&h, net_legal(0, false, false, 0));
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h_ack(&h, 5);
    rx_make(&rx, PEER2, h.s.generation, 5, h.now, 0, 1, NULL, 0);
    h_rx(&h, &rx);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.s.generation);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_WRITE);
    new_rg = h.fx.record.generation;
    CHECK(new_rg != old_rg);
    h_tick(&h, t + US(30));
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE);                                /* The stale erase does not run again. */
    h_done(&h, PWR_TOUCH_DONE_RECORD, true, old_rg);                               /* A late erase completion is ignored. */
    CHECK(h.s.rec_kind == PWR_TOUCH_REC_WRITE);
    h_done(&h, PWR_TOUCH_DONE_RECORD, true, new_rg);
    CHECK(h.s.rec_kind == PWR_TOUCH_REC_NONE && h.s.saved);
}

static void unbind_frame(pwr_touch_rx_t *rx, uint32_t gen, int64_t at)
{
    static const uint8_t body[2] = {0x5A, 0xA5};
    rx_make(rx, PEER, gen, 6, at, 4, 5, body, 2);
}

static void test_remote_unbind_and_malformed(void)
{
    H h;
    pwr_touch_rx_t rx;
    pwr_touch_logic_t before;
    int64_t t = h_linked(&h, US(0));
    int i;
    for (i = 0; i < 8; i++) {
        unbind_frame(&rx, h.s.generation, t + US(1));
        switch (i) {
        case 0: rx.data[12] = 0x5A; rx.data[13] = 0xA4; break;                     /* Wrong body. */
        case 1: rx.data[12] = 0xA5; rx.data[13] = 0x5A; break;                     /* Swapped body. */
        case 2: rx.data[11] = 1; rx.length = 13; break;                            /* One byte. */
        case 3: rx.data[11] = 3; rx.data[14] = 0; rx.length = 15; break;           /* Three bytes. */
        case 4: rx.data[11] = 0; rx.length = 12; break;                            /* No body. */
        case 5: rx.data[1] = 4; break;                                              /* State 4: a credential shape, wrong length. */
        case 6: rx.data[0] = 8; break;                                              /* Type 8 with a body. */
        default: rx.data[1] = 6; break;
        }
        before = h.s;
        h.now = t + US(1);
        h_rx(&h, &rx);
        CHECK(memcmp(&before, &h.s, sizeof(before)) == 0 && fx_quiet(&h.fx) && h.fx.diag.reason != PWR_TOUCH_REASON_NONE);
    }
    unbind_frame(&rx, h.s.generation, t + US(1));
    h.now = t + US(1);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_DISABLED && h.fx.tx_count == 0);                  /* No unbind echo to a peer that unbound. */
    CHECK(h.fx.peer.remove_count == 1 && memcmp(h.fx.peer.remove[0], PEER, 6) == 0);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_ERASE && h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_RELEASE);
    CHECK(h.fx.pause_update && h.fx.touch_lost);
    /* A repeated remote unbind is rejected: no peer anymore. */
    before = h.s;
    h_rx(&h, &rx);
    CHECK(memcmp(&before, &h.s, sizeof(before)) == 0 && fx_quiet(&h.fx));
    /* Unbind in HELLO, and from LOST. */
    h_hello(&h, US(10));
    h.now = US(10.5);
    unbind_frame(&rx, h.s.generation, h.now);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_DISABLED);
    t = h_linked(&h, US(20));
    h_tick(&h, t + US(10));
    h.now = t + US(10.5);
    unbind_frame(&rx, h.s.generation, h.now);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_DISABLED && !h.s.have_peer);
}

static void test_unbind_during_binding_and_candidate(void)
{
    H h;
    pwr_touch_rx_t rx;
    pwr_touch_snapshot_t s;
    /* Binding from DISABLED: no peer, nothing to send, no record to erase. */
    h_bind(&h, US(0));
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h.now = US(1);
    h_simple(&h, PWR_TOUCH_EV_UNBIND);
    CHECK(h.s.state == PWR_TOUCH_DISABLED && h.fx.peer.remove_broadcast && h.fx.tx_count == 0 &&
          h.fx.record.kind == PWR_TOUCH_REC_NONE && h.fx.net.mode == PWR_TOUCH_NET_RELEASE);
    CHECK(pwr_touch_logic_deadline(&h.s) == INT64_MAX);
    /* Binding with an old peer: unbind sends to it and erases. */
    {
        int64_t t = h_linked(&h, US(10));
        h.now = t + US(1);
        h_net(&h, net_legal(0, false, false, 0));
        h_simple(&h, PWR_TOUCH_EV_BIND_START);
        h.now = t + US(2);
        h_simple(&h, PWR_TOUCH_EV_UNBIND);
        CHECK(h.s.state == PWR_TOUCH_DISABLED && h.fx.tx_count == 0 &&          /* The old peer is not installed while binding. */
              h.fx.peer.remove_broadcast && h.fx.record.kind == PWR_TOUCH_REC_ERASE);
    }
    /* Unbind while a candidate install is in flight removes both peers. */
    {
        int64_t t = h_linked(&h, US(100));
        h.now = t + US(1);
        h_net(&h, net_legal(0, false, false, 0));
        h_simple(&h, PWR_TOUCH_EV_BIND_START);
        h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
        h_ack(&h, 9);
        rx_make(&rx, PEER2, h.s.generation, 9, h.now, 0, 1, NULL, 0);
        h_rx(&h, &rx);
        h_simple(&h, PWR_TOUCH_EV_UNBIND);
        CHECK(h.fx.peer.remove_count == 2 && h.s.state == PWR_TOUCH_DISABLED && !h.s.have_peer);
        CHECK(h.fx.tx_count == 0);                                                /* The candidate is not installed: nothing to send. */
        h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, 2);                              /* The late install result is ignored. */
        CHECK(h.fx.tx_count == 0 && h.s.state == PWR_TOUCH_DISABLED);
        s = snap(&h);
        CHECK(!s.have_peer);
    }
}

static void test_bind_start_ignored_while_install_in_flight(void)
{
    H h;
    pwr_touch_peer_t p = mkpeer(PEER, 6);
    h_init(&h, &p, 0);
    h_tick(&h, 0);                                                                /* Install requested, not completed. */
    h.now = US(1);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    CHECK(h.s.state == PWR_TOUCH_HELLO && !h.fx.peer.add_broadcast && !h.fx.net_valid);
}

static void test_reboot_with_old_durable_record(void)
{
    H h;
    pwr_touch_rx_t rx;
    pwr_touch_peer_t old = mkpeer(PEER, 6);
    uint8_t blob[8];
    pwr_touch_peer_t loaded;
    /* The record of the old peer is durable; a replacement bind commits fail; the device reboots. */
    int64_t t = h_linked(&h, US(0));
    h.now = t + US(1);
    h_net(&h, net_legal(0, false, false, 0));
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h_ack(&h, 9);
    rx_make(&rx, PEER2, h.s.generation, 9, h.now, 0, 1, NULL, 0);
    h_rx(&h, &rx);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.s.generation);
    h_done(&h, PWR_TOUCH_DONE_RECORD, false, h.fx.record.generation);
    CHECK(!snap(&h).persist_ok && memcmp(h.s.peer.addr, PEER2, 6) == 0);          /* Live this boot. */
    /* Reboot: the flash still holds the old record. */
    pwr_touch_record_encode(&old, blob);
    CHECK(pwr_touch_record_decode(blob, 8, &loaded));
    h_init(&h, &loaded, US(500));
    h_tick(&h, US(500));
    CHECK(h.s.state == PWR_TOUCH_HELLO && memcmp(h.s.peer.addr, PEER, 6) == 0 && h.fx.peer.add_peer);
}

static void test_preference_change(void)
{
    H h;
    pwr_touch_input_t ev;
    int64_t t = h_linked(&h, US(0));
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_TOUCH_EV_PREFERENCE;
    ev.ok = true;
    h.now = t + US(1);
    h_event(&h, &ev);
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_BOUND && h.fx.net.prefer_touch && h.fx.net.reconcile_ap &&
          h.fx.net.channel == 6 && h.s.state == PWR_TOUCH_LINKED);
    h_event(&h, &ev);
    CHECK(!h.fx.net_valid);                                                       /* Unchanged: no request. */
    ev.ok = false;
    h_event(&h, &ev);
    CHECK(h.fx.net_valid && !h.fx.net.prefer_touch && h.fx.net.reconcile_ap);
    /* During binding the setting changes the post-bind policy only. */
    h_net(&h, net_legal(0, false, false, 0));
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    ev.ok = true;
    {
        int64_t dl = h.s.bind_deadline_us;
        h_event(&h, &ev);
        CHECK(!h.fx.net_valid && h.s.bind_deadline_us == dl && h.s.prefer_touch);
    }
    /* Disabled: stored, no request. */
    h_init(&h, NULL, 0);
    h_event(&h, &ev);
    CHECK(!h.fx.net_valid && h.s.prefer_touch);
}

/* Contract: channel_conflict keeps its ESP-NOW meaning, while error holds no conflict text while the Touch is
 * reachable; LINKED is always reachable, so the conflict shows only in channel_conflict there.
 * Defect it catches: the conflict error becoming visible (and the HA touch_problem sensor true) on a working link.
 * No existing test reads error after a conflict arrives on a linked peer. */
static void test_net_status_publishes_conflict(void)
{
    H h;
    pwr_touch_net_t n;
    pwr_touch_snapshot_t s;
    int64_t t = h_linked(&h, US(0));
    h.now = t + US(1);
    n = net_legal(0, true, true, 6);
    n.station_up = true; n.station_channel = 11; n.conflict = true;
    h_net(&h, n);
    CHECK(h.fx.publish);
    s = snap(&h);
    CHECK(s.wifi_channel == 11 && s.channel_conflict && s.reachable && s.error == PWR_TOUCH_ERR_NONE && s.channel == 6);
    h_net(&h, n);
    CHECK(!h.fx.publish);
    n.station_up = false; n.conflict = false;
    h_net(&h, n);
    s = snap(&h);
    CHECK(s.wifi_channel == 0 && !s.channel_conflict && s.error == PWR_TOUCH_ERR_NONE);
}

/* ---------------------------------------------------------------- rejection without effects */

/* Feeds one message and checks that the logic bytes are unchanged and only the diagnostic is filled. */
static void expect_reject(H *h, const pwr_touch_rx_t *rx, pwr_touch_reason_t reason)
{
    pwr_touch_logic_t before = h->s;
    h_rx(h, rx);
    CHECK(memcmp(&before, &h->s, sizeof(before)) == 0);
    CHECK(fx_quiet(&h->fx) && h->fx.tx_count == 0 && !h->fx.net_valid && h->fx.action.kind == PWR_TOUCH_ACT_NONE);
    CHECK(h->fx.diag.reason == reason);
}

static void test_admission_rejections_no_effects(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t rec[103], b[4];
    size_t n;
    int64_t t = h_linked(&h, US(0));
    h.now = t + US(1);
    /* Lengths 0..11. */
    for (n = 0; n < 12; n++) {
        rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0);
        rx.length = (uint16_t)n;
        expect_reject(&h, &rx, PWR_TOUCH_REASON_SHORT);
    }
    /* Oversize and inconsistent sizes. */
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0);
    rx.length = 251;
    expect_reject(&h, &rx, PWR_TOUCH_REASON_OVERSIZE);
    rx.length = 4000;
    expect_reject(&h, &rx, PWR_TOUCH_REASON_OVERSIZE);
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0);
    rx.length = 18;
    expect_reject(&h, &rx, PWR_TOUCH_REASON_LENGTH);
    rx.length = 20;
    expect_reject(&h, &rx, PWR_TOUCH_REASON_LENGTH);
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0);
    rx.data[11] = 6;
    expect_reject(&h, &rx, PWR_TOUCH_REASON_LENGTH);
    /* Identity. */
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0); rx.data[2] = 0xE1;
    expect_reject(&h, &rx, PWR_TOUCH_REASON_IDENTITY);
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0); rx.data[3] = 0xCE;
    expect_reject(&h, &rx, PWR_TOUCH_REASON_IDENTITY);
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0); rx.data[4] = 0x0F;
    expect_reject(&h, &rx, PWR_TOUCH_REASON_IDENTITY);
    /* Destinations and source. */
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0); rx.data[10] ^= 1;
    expect_reject(&h, &rx, PWR_TOUCH_REASON_DESTINATION);
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0); memcpy(rx.destination, BCAST, 6);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_DESTINATION);
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0); memcpy(rx.source, PEER2, 6);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_SOURCE);
    rx_frame(&rx, h.s.generation + 1, h.now, 1, NULL, 0);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_GENERATION);
    rx_frame(&rx, h.s.generation - 1, h.now, 1, NULL, 0);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_GENERATION);
    /* Unsolicited bind reply and other unknown envelopes. */
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 0, 1, NULL, 0);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_SHAPE);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 1, 1, NULL, 0);                    /* Advertisement-shaped. */
    expect_reject(&h, &rx, PWR_TOUCH_REASON_SHAPE);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 2, 5, NULL, 0);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_SHAPE);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 9, 9, NULL, 0);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_SHAPE);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 8, 4, NULL, 0);                    /* Keepalive type, wrong state. */
    expect_reject(&h, &rx, PWR_TOUCH_REASON_SHAPE);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 8, 5, b, 1);                       /* Keepalive with a body. */
    expect_reject(&h, &rx, PWR_TOUCH_REASON_SHAPE);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 5, 5, NULL, 0);                    /* Empty 05/05. */
    expect_reject(&h, &rx, PWR_TOUCH_REASON_SHAPE);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 4, 4, NULL, 0);                    /* Empty 04/04. */
    expect_reject(&h, &rx, PWR_TOUCH_REASON_SHAPE);
    memset(rec, 0, sizeof(rec));
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 4, 4, rec, 102);                   /* Credential record of 102 bytes. */
    expect_reject(&h, &rx, PWR_TOUCH_REASON_SHAPE);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 4, 5, rec, 103);                   /* Wrong state for credentials. */
    expect_reject(&h, &rx, PWR_TOUCH_REASON_SHAPE);
    /* Unterminated credential strings: raw and framed. */
    cred_rec(rec, "s", "p");
    unterm_ssid(rec);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 4, 4, rec, 103);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_CREDENTIALS);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 3, 5, rec, 103);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_CREDENTIALS);
    cred_rec(rec, "s", "p");
    unterm_pass(rec);
    rx_make(&rx, PEER, h.s.generation, 6, h.now, 4, 4, rec, 103);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_CREDENTIALS);
    rx_frame(&rx, h.s.generation, h.now, 8, rec, 103);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_CREDENTIALS);
    /* Truncated, bad head, bad tail, bad CRC. */
    rx_frame(&rx, h.s.generation, h.now, 4, (uint8_t[]){60, 0, 0, 0}, 4);
    {
        pwr_touch_rx_t g = rx;
        g.length = 22; g.data[11] = 10;                                             /* One byte short. */
        expect_reject(&h, &g, PWR_TOUCH_REASON_FRAME);
        g = rx; g.data[12] = 0xAB;
        expect_reject(&h, &g, PWR_TOUCH_REASON_FRAME);
        g = rx; g.data[12 + 10] = 0xA4;
        expect_reject(&h, &g, PWR_TOUCH_REASON_FRAME);
        g = rx; g.data[12 + 9] ^= 0x01;
        expect_reject(&h, &g, PWR_TOUCH_REASON_FRAME);
        g = rx; g.data[12 + 7] ^= 0x01;
        expect_reject(&h, &g, PWR_TOUCH_REASON_CRC);
        g = rx; g.data[12 + 3] ^= 0x01;
        expect_reject(&h, &g, PWR_TOUCH_REASON_CRC);
        g = rx; { uint8_t t2 = g.data[12 + 7]; g.data[12 + 7] = g.data[12 + 8]; g.data[12 + 8] = t2; }
        expect_reject(&h, &g, PWR_TOUCH_REASON_CRC);                                /* High byte first. */
    }
    /* Known commands with bad payloads. */
    b[0] = 5; b[1] = 1;
    rx_frame(&rx, h.s.generation, h.now, 2, b, 2);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_PAYLOAD);                               /* Unknown selector. */
    b[0] = 0; b[1] = 2;
    rx_frame(&rx, h.s.generation, h.now, 2, b, 2);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_PAYLOAD);                               /* Invalid boolean. */
    rx_frame(&rx, h.s.generation, h.now, 2, b, 1);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_PAYLOAD);
    b[0] = 2; b[1] = 0;
    rx_frame(&rx, h.s.generation, h.now, 3, b, 2);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_PAYLOAD);                               /* Unknown index. */
    b[0] = 0; b[1] = 0; b[2] = 0; b[3] = 0;
    rx_frame(&rx, h.s.generation, h.now, 4, b, 4);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_PAYLOAD);                               /* Duration 0. */
    b[0] = 0x81; b[1] = 0x51; b[2] = 0x01; b[3] = 0;                                /* 86401. */
    rx_frame(&rx, h.s.generation, h.now, 4, b, 4);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_PAYLOAD);
    rx_frame(&rx, h.s.generation, h.now, 1, b, 1);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_PAYLOAD);                               /* Poll with data. */
    rx_frame(&rx, h.s.generation, h.now, 5, b, 1);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_PAYLOAD);                               /* Energy reset with data. */
    rx_frame(&rx, h.s.generation, h.now, 8, b, 4);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_PAYLOAD);                               /* Credentials of the wrong length. */
    /* Rejected messages never refresh the link timer. */
    CHECK(h.s.last_rx_us == t);
    h_tick(&h, t + US(10));
    CHECK(h.s.state == PWR_TOUCH_LOST);
}

static void test_rejections_by_state(void)
{
    H h;
    pwr_touch_rx_t rx;
    pwr_touch_peer_t p = mkpeer(PEER, 6);
    /* DISABLED: every message is rejected. */
    h_init(&h, NULL, 0);
    rx_frame(&rx, h.s.generation, 0, 1, NULL, 0);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_STATE);
    unbind_frame(&rx, h.s.generation, 0);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_STATE);
    rx_make(&rx, PEER, h.s.generation, 6, 0, 0, 1, NULL, 0);                        /* An unsolicited bind reply. */
    expect_reject(&h, &rx, PWR_TOUCH_REASON_STATE);
    /* HELLO with the install still in flight: not admitted. */
    h_init(&h, &p, 0);
    h_tick(&h, 0);
    rx_frame(&rx, h.s.generation, 0, 1, NULL, 0);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_STATE);
    /* Station address not set: fail closed. */
    memset(&h, 0, sizeof(h));
    pwr_touch_logic_init(&h.s, &p, 0);
    h_tick(&h, 0);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.s.generation);
    rx_frame(&rx, h.s.generation, 0, 1, NULL, 0);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_DESTINATION);
    /* While binding, a bind reply is rejected until the legal list exists. */
    h_init(&h, NULL, 0);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    rx_make(&rx, PEER, h.s.generation, 6, 1, 0, 1, NULL, 0);
    expect_reject(&h, &rx, PWR_TOUCH_REASON_CHANNEL);
}

/* ---------------------------------------------------------------- generated timelines */

/* Contract: a long generated link timeline keeps the transmission budget, the generation echo, and the deadline
 * invariant on every step, and the literal 10 s lost threshold is the only boundary at which LINKED becomes LOST.
 * Defect it catches: a timer that stays overdue after a tick, a lost transition before or long after 10 s without a
 * frame, or a state that stops sending status.
 * Why no stronger test: the fixed-timeline tests pin single transitions; only this sweep crosses many wake latencies
 * and interleaved polls, and the production constant is replaced by the literal 10000000 so a changed threshold is
 * detected. */
static void test_generated_link_timeline(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint32_t seed = 12345;
    int step;
    int64_t t = US(0);
    int polled_before = 0, lost_seen = 0;
    h_hello(&h, t);
    for (step = 0; step < 4000; step++) {
        int64_t dl;
        pwr_touch_state_t before = h.s.state;
        seed = seed * 1664525u + 1013904223u;
        /* Sleep up to the deadline, sometimes later. */
        dl = pwr_touch_logic_deadline(&h.s);
        CHECK(dl != INT64_MAX && dl >= 0);
        if (dl <= t) dl = t;
        t = dl + (int64_t)(seed >> 20) % 3000;
        h_tick(&h, t);
        CHECK(h.fx.tx_count <= 3);
        CHECK(h.fx.generation == h.s.generation);
        /* Time never runs backward through the deadline: after a tick nothing stays overdue. */
        CHECK(pwr_touch_logic_deadline(&h.s) > t || (h.s.state == PWR_TOUCH_BINDING));
        if ((seed >> 8) % 7 == 0) {
            /* A poll arrives. */
            t += 500;
            rx_frame(&rx, h.s.generation, t - 200, 1, NULL, 0);
            h.now = t;
            h_rx(&h, &rx);
            CHECK(h.s.state == PWR_TOUCH_LINKED && h.fx.tx_count >= 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_STATUS);
            polled_before = 1;
        }
        if (before == PWR_TOUCH_LINKED && h.s.state == PWR_TOUCH_LOST) {
            lost_seen++;
            CHECK(h.s.has_rx && t - h.s.last_rx_us >= 10000000);                   /* Literal 10 s lost threshold. */
            CHECK(h.fx.touch_lost && h.fx.pause_update);
        }
        if (h.s.state == PWR_TOUCH_LINKED) {
            CHECK(t - h.s.last_rx_us < 10000000 + 4000);
        }
    }
    CHECK(polled_before && lost_seen > 0);
}

/* The same generated timeline checks the hello sequence has exactly the documented cadence with no polls. */
static void test_generated_hello_cadence(void)
{
    H h;
    int hellos = 0, linkups = 0, i;
    int64_t t;
    int64_t t0 = h_hello(&h, US(1));
    hellos = 1;
    for (t = t0; t <= t0 + US(60); t += US(0.1)) {
        h_tick(&h, t);
        for (i = 0; i < h.fx.tx_count; i++) {
            if (h.fx.tx[i].kind == PWR_TOUCH_TX_HELLO) hellos++;
            if (h.fx.tx[i].kind == PWR_TOUCH_TX_LINKUP) linkups++;
        }
    }
    CHECK(hellos == 13 && linkups == 12);                                         /* t0, +5, ..., +60 and one link-up per round. */
}

/* A generated bind cycle: walks the whole window with prompt acks and checks the advertisement schedule. */
static void test_generated_bind_window(void)
{
    H h;
    int64_t t = US(0);
    int adverts = 0, i;
    uint8_t seen[16];
    memset(seen, 0, sizeof(seen));
    h_bind(&h, t);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    while (h.s.state == PWR_TOUCH_BINDING) {
        t += US(0.1);
        h.now = t;
        if (h.s.bind_phase == 1) {
            h_ack(&h, h.s.dwell_ch);
            for (i = 0; i < h.fx.tx_count; i++) {
                if (h.fx.tx[i].kind == PWR_TOUCH_TX_ADVERT) {
                    adverts++;
                    seen[h.s.dwell_ch]++;
                }
            }
        }
        h_tick(&h, t);
        for (i = 0; i < h.fx.tx_count; i++) {
            if (h.fx.tx[i].kind == PWR_TOUCH_TX_ADVERT) {
                adverts++;
                seen[h.s.dwell_ch]++;
            }
        }
        CHECK(t <= US(195) + US(0.2));
    }
    CHECK(h.s.state == PWR_TOUCH_DISABLED);
    CHECK(adverts == 103);                                                        /* 195 s: 12 full dwells of 8, the 13th cut after 7. */
    for (i = 1; i <= 12; i++) CHECK(seen[k_order13[i - 1]] == 8);
    CHECK(seen[13] == 7);                                                         /* Channel 13 is last in the order. */
    CHECK(seen[0] == 0 && seen[14] == 0);
}

/* Network status with the station up on a channel. */
static pwr_touch_net_t net_station(uint8_t ch)
{
    pwr_touch_net_t n = net_legal(0, false, false, 0);
    n.station_up = true;
    n.station_channel = ch;
    n.channel = ch;
    return n;
}

/* Justification. Invariant: when the station is up at the bind start, the window keeps it: no channel stepping, the only
 * network request is a release (no constraint, so the manager neither stops joins and scans nor changes the channel), an
 * advertisement every 2 s for the whole 120 s, and no later network request however the station behaves. Defect it
 * catches: the bench failure where stepping off the Wi-Fi channel made the Touch reply arrive on another channel and the
 * station drop for the window, or a keep mode that still asks for a channel or an exclusive bind. Why no stronger test
 * exists: the mode is new after the bench failure. */
static void test_bind_keep_station_channel_mode(void)
{
    H h;
    pwr_touch_rx_t rx;
    int adverts = 0, i;
    h_init(&h, NULL, US(10));
    h_net(&h, net_station(6));
    h.now = US(10);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    CHECK(h.s.state == PWR_TOUCH_BINDING && h.s.bind_keep && h.s.bind_phase == 4);
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_RELEASE && h.fx.net.channel == 0);   /* No constraint on the radio. */
    CHECK(h.s.bind_deadline_us == US(130));                                       /* 120 s from admission. */
    CHECK(h.fx.tx_count == 0);                                                    /* The broadcast peer is not installed yet. */
    h.now = US(10.1);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_ADVERT);          /* At once, no acknowledgement to wait for. */
    adverts = 1;
    CHECK(pwr_touch_logic_deadline(&h.s) == US(12.1));
    for (i = 1; i <= 59; i++) {                                                   /* Ticks every 2 s up to the window end. */
        h_tick(&h, US(10.1) + US(2 * i) - 1);
        CHECK(h.fx.tx_count == 0 && !h.fx.net_valid);
        h_tick(&h, US(10.1) + US(2 * i));
        CHECK(h.s.state == PWR_TOUCH_BINDING);
        CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_ADVERT && !h.fx.net_valid);
        adverts += h.fx.tx_count;
        /* The station may drop and return: no channel request ever follows. */
        h.now = US(10.1) + US(2 * i) + 1;
        h_net(&h, i % 2 ? net_station(0) : net_station(11));
        CHECK(!h.fx.net_valid && h.fx.tx_count == 0 && h.s.bind_phase == 4);
    }
    h_tick(&h, US(130) - 1);
    CHECK(h.s.state == PWR_TOUCH_BINDING && h.fx.tx_count == 0);
    h_tick(&h, US(130));
    CHECK(adverts == 60);                                                         /* 120 s window: 0, 2, ..., 118 s after the peer. */
    CHECK(h.s.state == PWR_TOUCH_DISABLED && h.fx.peer.remove_broadcast && h.fx.net_valid &&
          h.fx.net.mode == PWR_TOUCH_NET_RELEASE);                                /* The timeout restores nothing to undo. */
    /* A reply on the kept channel is accepted like any other (fresh window). */
    h.now = US(300);
    h_net(&h, net_station(6));
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h.now = US(312);
    rx_make(&rx, PEER, h.s.generation, 6, US(311.9), 0, 1, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_HELLO && h.s.peer.channel == 6 && h.fx.net.mode == PWR_TOUCH_NET_BOUND);
}

/* Justification. Invariant: a station that is not up steps through the channel order of a partial legal list (6, 11 first,
 * then ascending), the window is the legal count times 15 s, and a late legal list sets the window when it arrives.
 * Defect it catches: an order or window that assumes 13 channels, or a window that is not recomputed after a late list.
 * Why no stronger test exists: the earlier tests used the 13-channel list only. */
static void test_bind_order_and_window_follow_legal_list(void)
{
    H h;
    pwr_touch_net_t n = net_legal(0, false, false, 0);
    static const uint8_t legal[7] = {2, 3, 5, 6, 9, 11, 12};
    static const uint8_t want[7] = {6, 11, 2, 3, 5, 9, 12};
    int i;
    memset(n.legal, 0, sizeof(n.legal));
    memcpy(n.legal, legal, sizeof(legal));
    n.legal_count = 7;
    h_init(&h, NULL, US(0));
    h_net(&h, n);
    h.now = US(0);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    CHECK(h.s.bind_deadline_us == US(105));                                       /* 7 channels x 15 s. */
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    for (i = 0; i < 7; i++) {
        CHECK(h.s.dwell_ch == want[i] && h.s.bind_phase == 1);
        h.now = US(15.0 * i) + US(0.1);
        n.generation = h.s.net_gen;                                               /* Acknowledge with the same partial list. */
        n.ready = true;
        n.channel_ok = true;
        n.channel = want[i];
        h_net(&h, n);
        h_tick(&h, US(15.0 * i) + US(15.1));
        if (i < 6) CHECK(h.fx.net_valid && h.fx.net.channel == want[i + 1]);
    }
    /* No 1, 6, 11 in the list at all: ascending order. */
    memset(n.legal, 0, sizeof(n.legal));
    n.legal[0] = 3; n.legal[1] = 4; n.legal_count = 2;
    h_init(&h, NULL, US(0));
    h_net(&h, n);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    CHECK(h.s.dwell_ch == 3 && h.s.bind_deadline_us == US(30));
    /* The list arrives after the start: the window is set then. */
    h_init(&h, NULL, US(0));
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    CHECK(h.s.bind_phase == 0 && h.s.bind_deadline_us == US(210));                /* Placeholder: 14 channels, replaced when the list arrives. */
    h.now = US(4);
    n.legal_count = 7;
    memset(n.legal, 0, sizeof(n.legal));
    memcpy(n.legal, legal, sizeof(legal));
    n.generation = h.s.net_gen;
    n.ready = true;
    n.channel_ok = true;
    h_net(&h, n);
    CHECK(h.s.dwell_ch == 6 && h.s.bind_deadline_us == US(105));                  /* Admission time + 7 x 15 s. */
}

/* Justification. Invariant: every message that arrives while binding, admitted or rejected, carries a diagnostic marked
 * binding with the receive channel and the last two source bytes, and nothing outside the window is marked. Defect it
 * catches: the bench log showing no rx lines at all (an admitted bind reply produced no diagnostic and rejected frames were
 * throttled), which made a missed reply indistinguishable from a rejected one. */
static void test_binding_frames_always_produce_diagnostics(void)
{
    H h;
    pwr_touch_rx_t rx;
    int i;
    h_bind(&h, US(0));
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    h_ack(&h, 1);
    /* Rejected frames: wrong shape, stale generation, channel that is not legal. */
    for (i = 0; i < 3; i++) {
        uint8_t ch = i == 2 ? 20 : 1;
        h.now = US(1 + i);
        rx_make(&rx, PEER, h.s.generation + (i == 1 ? 5u : 0u), ch, h.now, i == 0 ? 5 : 0, i == 0 ? 5 : 1, NULL, 0);
        h_rx(&h, &rx);
        CHECK(h.fx.diag.reason != PWR_TOUCH_REASON_NONE && h.fx.diag.reason != PWR_TOUCH_REASON_BIND_REPLY);
        CHECK(h.fx.diag.binding && h.fx.diag.channel == ch);
        CHECK(h.fx.diag.src[0] == PEER[4] && h.fx.diag.src[1] == PEER[5]);
    }
    /* The admitted reply. */
    h.now = US(10);
    rx_make(&rx, PEER, h.s.generation, 1, h.now, 0, 1, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_HELLO);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_BIND_REPLY && h.fx.diag.binding);
    CHECK(h.fx.diag.src[0] == PEER[4] && h.fx.diag.src[1] == PEER[5] && h.fx.diag.type == 0 && h.fx.diag.state == 1 &&
          h.fx.diag.declared_len == 12 && h.fx.diag.channel == 1);
    /* Outside the window the same kind of frame is not marked binding. */
    h.now = US(11);
    rx_make(&rx, PEER, h.s.generation, 1, h.now, 5, 5, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason != PWR_TOUCH_REASON_NONE && !h.fx.diag.binding);
}

/* ---------------------------------------------------------------- link state and the countdown pause */

/* Applies the pause update of touch effects to the owner logic, as the owner does. */
static void apply_touch_pause(sim_t *s, const pwr_touch_effects_t *fx, int64_t t)
{
    if (fx->pause_update) pwr_logic_pause(&s->l, PWR_PAUSE_TOUCH_LOST, fx->touch_lost, t);
}

/* Boots a simulator with the relay on and a linked Touch whose last poll arrived at the returned time. */
static int64_t pause_setup(sim_t *s, H *h)
{
    int64_t t0;
    pwr_touch_rx_t rx;
    sim_new(s);
    s->cfg.relay_boot = PWR_BOOT_OFF;
    sim_boot(s, false, false);
    sim_cmd(s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
    t0 = s->now;
    {
        pwr_touch_peer_t p = mkpeer(PEER, 6);
        h_init(h, &p, t0);
    }
    h_tick(h, t0);
    apply_touch_pause(s, &h->fx, t0);
    h_done(h, PWR_TOUCH_DONE_PEER_ADD, true, h->s.generation);
    h->now = t0 + US(0.2);
    rx_frame(&rx, h->s.generation, h->now, 1, NULL, 0);
    h_rx(h, &rx);
    apply_touch_pause(s, &h->fx, h->now);
    return h->now;
}

static void test_touch_loss_pauses_and_reconnect_resumes(void)
{
    sim_t s;
    H h;
    pwr_touch_rx_t rx;
    int64_t t = pause_setup(&s, &h);
    CHECK(h.s.state == PWR_TOUCH_LINKED && !s.l.pause_reasons);
    /* A Touch-owned countdown (direct logic start: the radio has no start trigger yet) runs while linked. */
    s.now = t + US(1);
    CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_TOUCH, false, 100).status == 200);
    CHECK(s.l.cd == PWR_CD_RUNNING && pwr_logic_countdown_left_us(&s.l, t + US(1)) == US(100));
    /* The link is lost at exactly 10 s without a frame: the countdown pauses with the time it ran (9 s). */
    h_tick(&h, t + US(10));
    CHECK(h.s.state == PWR_TOUCH_LOST);
    apply_touch_pause(&s, &h.fx, t + US(10));
    CHECK(s.l.cd == PWR_CD_PAUSED && (s.l.pause_reasons & PWR_PAUSE_TOUCH_LOST));
    CHECK(pwr_logic_countdown_left_us(&s.l, t + US(10)) == US(91));
    CHECK(pwr_logic_countdown_left_us(&s.l, t + US(50)) == US(91));               /* Frozen while lost. */
    /* Reconnect: the remaining fraction is preserved and the countdown resumes. */
    h.now = t + US(50);
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0);
    h_rx(&h, &rx);
    apply_touch_pause(&s, &h.fx, h.now);
    CHECK(h.s.state == PWR_TOUCH_LINKED && s.l.cd == PWR_CD_RUNNING && !(s.l.pause_reasons & PWR_PAUSE_TOUCH_LOST));
    CHECK(pwr_logic_countdown_left_us(&s.l, t + US(60)) == US(81));
}

static void test_touch_cmd_lost_and_ota_combinations(void)
{
    sim_t s;
    H h;
    pwr_touch_rx_t rx;
    int64_t t = pause_setup(&s, &h);
    s.now = t + US(1);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_TOUCH, false, 100);
    pwr_logic_pause(&s.l, PWR_PAUSE_TOUCH_CMD, true, t + US(2));                  /* A future verified Touch pause. */
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, true, t + US(3));
    h_tick(&h, t + US(10));
    apply_touch_pause(&s, &h.fx, t + US(10));
    CHECK(pwr_logic_effective_pause(&s.l) == (PWR_PAUSE_TOUCH_LOST | PWR_PAUSE_TOUCH_CMD | PWR_PAUSE_OTA));
    h.now = t + US(20);
    rx_frame(&rx, h.s.generation, h.now, 1, NULL, 0);
    h_rx(&h, &rx);
    apply_touch_pause(&s, &h.fx, h.now);
    CHECK(s.l.cd == PWR_CD_PAUSED);                                               /* Reconnect clears only touch_lost. */
    CHECK(pwr_logic_effective_pause(&s.l) == (PWR_PAUSE_TOUCH_CMD | PWR_PAUSE_OTA) && s.l.ota);
    pwr_logic_pause(&s.l, PWR_PAUSE_TOUCH_CMD, false, t + US(21));
    CHECK(s.l.cd == PWR_CD_PAUSED);
    pwr_logic_pause(&s.l, PWR_PAUSE_OTA, false, t + US(22));
    CHECK(s.l.cd == PWR_CD_RUNNING);
}

static void test_unbind_holds_touch_countdown(void)
{
    sim_t s;
    H h;
    int64_t t = pause_setup(&s, &h);
    s.now = t + US(1);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_TOUCH, false, 100);
    h.now = t + US(5);
    h_simple(&h, PWR_TOUCH_EV_UNBIND);
    apply_touch_pause(&s, &h.fx, h.now);
    CHECK(h.s.state == PWR_TOUCH_DISABLED && s.l.cd == PWR_CD_PAUSED);
    CHECK(pwr_logic_countdown_left_us(&s.l, t + US(500)) == US(96));              /* Held, not cancelled, not elapsing. */
    /* A bind window also holds a Touch countdown. */
    pause_setup(&s, &h);
    t = h.now;
    s.now = t + US(1);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_TOUCH, false, 100);
    h.now = t + US(2);
    h_net(&h, net_legal(0, false, false, 0));
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    apply_touch_pause(&s, &h.fx, h.now);
    CHECK(h.s.state == PWR_TOUCH_BINDING && s.l.cd == PWR_CD_PAUSED);
}

static void test_web_and_ha_countdowns_ignore_touch_link(void)
{
    sim_t s;
    H h;
    int64_t t = pause_setup(&s, &h);
    s.now = t + US(1);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_WEB, false, 100);
    h_tick(&h, t + US(10));
    apply_touch_pause(&s, &h.fx, t + US(10));
    CHECK(h.s.state == PWR_TOUCH_LOST && s.l.cd == PWR_CD_RUNNING);
    CHECK(pwr_logic_countdown_left_us(&s.l, t + US(11)) == US(90));
    h.now = t + US(12);
    h_simple(&h, PWR_TOUCH_EV_UNBIND);
    apply_touch_pause(&s, &h.fx, h.now);
    CHECK(s.l.cd == PWR_CD_RUNNING);
    s.now = t + US(13);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_HA, false, 50);
    CHECK(s.l.cd == PWR_CD_RUNNING && pwr_logic_countdown_left_us(&s.l, t + US(14)) == US(49));
}

static void test_relay_off_and_trip_cancel_paused_touch_countdown(void)
{
    sim_t s;
    H h;
    pwr_effects_t fx;
    pwr_trip_request_t req;
    int64_t t = pause_setup(&s, &h);
    s.now = t + US(1);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_TOUCH, false, 100);
    h_tick(&h, t + US(10));
    apply_touch_pause(&s, &h.fx, t + US(10));
    CHECK(s.l.cd == PWR_CD_PAUSED);
    s.now = t + US(11);
    CHECK(sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, false, 0).status == 200);
    CHECK(s.l.cd == PWR_CD_IDLE);                                                 /* Relay off cancels a paused countdown. */
    /* A trip cancels it too. */
    pause_setup(&s, &h);
    t = h.now;
    s.now = t + US(1);
    sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_TOUCH, false, 100);
    h_tick(&h, t + US(10));
    apply_touch_pause(&s, &h.fx, t + US(10));
    memset(&req, 0, sizeof(req));
    memset(&fx, 0, sizeof(fx));
    req.trip = true; req.check = PWR_CHECK_P1; req.value = 3000; req.unit = PWR_UNIT_W; req.uptime_us = t + US(11);
    pwr_logic_trip(&s.l, &req, t + US(11), &fx);
    CHECK(s.l.cd == PWR_CD_IDLE && s.l.lockout && !s.l.relay);
}

/* ---------------------------------------------------------------- main */

/* Converts the status of the real pure network manager into the form that the adapter feeds to the logic. It repeats the
 * mapping of net_poll() in pwr_touch.c: generation = pd_netpol_mgr_status_generation(), ready = manager ready,
 * channel_ok = no manager error, channel = radio channel. */
static pwr_touch_net_t net_from_manager(const pd_netpol_mgr_t *m, uint8_t radio_channel)
{
    pwr_touch_net_t n = net_legal(pd_netpol_mgr_status_generation(m), m->ready, m->error == PD_NETPOL_ERR_NONE, radio_channel);
    return n;
}

/* Justification. Invariant: a channel-set failure that the real network manager reports (ready false, error set, the
 * failed request generation) moves binding to the next legal channel after 1 s, and a later success is acknowledged.
 * Defect it catches: waiting for a success-shaped acknowledgement, which stalls binding for the whole 120 s window
 * because the manager never retries the failed generation and channel. Why the other tests miss it: they used a
 * hand-made failure with ready true, a shape the manager never produces. */
static void test_bind_dwell_failure_with_real_manager_result(void)
{
    H h;
    pd_netpol_mgr_t m;
    pd_netpol_request_t req;
    pd_netpol_in_t in;
    pd_netpol_out_t out;
    uint8_t legal[13];
    int i, failed;
    int64_t t = 0;
    for (i = 0; i < 13; i++) legal[i] = (uint8_t)(i + 1);
    memset(&in, 0, sizeof(in));
    in.radio_channel = 6;
    pd_netpol_mgr_init(&m);
    h_bind(&h, t);
    h_done(&h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h.s.generation);
    for (failed = 0; failed < 3; failed++) {
        /* The logic asked for channel failed+1. The manager tries it and the driver refuses. */
        CHECK(h.s.dwell_ch == k_order13[failed] && h.s.bind_phase == 1);
        memset(&req, 0, sizeof(req));
        req.generation = h.s.net_gen;
        req.mode = PD_NETPOL_MODE_BIND;
        req.channel = h.s.dwell_ch;
        pd_netpol_mgr_step(&m, &req, &in, legal, sizeof(legal), &out);
        CHECK(out.set_channel && out.channel == req.channel);
        pd_netpol_mgr_channel_result(&m, req.generation, req.channel, false);
        CHECK(!m.ready && m.error == PD_NETPOL_ERR_SET);                       /* The shape that the review found. */
        t += US(0.1);
        h.now = t;
        h_net(&h, net_from_manager(&m, in.radio_channel));
        CHECK(h.s.bind_phase == 3 && h.fx.tx_count == 0);                      /* The failure was consumed: retry, no advertisement. */
        /* The manager does not repeat the failed generation and channel, so only the logic can move on. */
        pd_netpol_mgr_step(&m, &req, &in, legal, sizeof(legal), &out);
        CHECK(!out.set_channel);
        t += 999999;
        h_tick(&h, t);
        CHECK(h.s.bind_phase == 3 && !h.fx.net_valid);                         /* The literal 1 s retry is not due yet. */
        t += 1;
        h_tick(&h, t);
        CHECK(h.fx.net_valid && h.fx.net.channel == k_order13[failed + 1] && h.s.bind_phase == 1);
    }
    /* Channel 2 (fourth in the order) works: the acknowledgement carries the new generation and the dwell and advertisement start. */
    memset(&req, 0, sizeof(req));
    req.generation = h.s.net_gen;
    req.mode = PD_NETPOL_MODE_BIND;
    req.channel = h.s.dwell_ch;
    pd_netpol_mgr_step(&m, &req, &in, legal, sizeof(legal), &out);
    CHECK(out.set_channel && out.channel == 2);
    pd_netpol_mgr_channel_result(&m, req.generation, req.channel, true);
    in.radio_channel = 2;
    t += US(0.1);
    h.now = t;
    h_net(&h, net_from_manager(&m, 2));
    CHECK(h.s.bind_phase == 2 && h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_ADVERT);
    CHECK(h.s.state == PWR_TOUCH_BINDING);
}

/* Justification. Invariant: a credential action carries the callback arrival time, and the 400 ms rule of every Touch
 * mutation applies to it: at 399999 us it is live, at 400000 us and later it is expired and the owner saves nothing.
 * Defect it catches: applying a credential record that waited behind a flash operation. Coverage: the owner branch calls
 * pwr_touch_action_expired() before the settings helper (pwr_control.c touch_apply); that code runs only on the device, so
 * the decision and the arrival stamp of both credential routes are tested here. */
static void test_credential_actions_carry_arrival_and_expire_at_400ms(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t rec[103];
    int form;
    for (form = 0; form < 3; form++) {
        int64_t t0 = h_hello(&h, US(10));
        cred_rec(rec, "net-y", "pw-y");
        h.now = t0 + US(0.2);
        if (form == 0) rx_make(&rx, PEER, h.s.generation, 6, h.now, 4, 4, rec, 103);
        else if (form == 1) rx_make(&rx, PEER, h.s.generation, 6, h.now, 3, 5, rec, 103);
        else rx_frame(&rx, h.s.generation, h.now, 8, rec, 103);
        h_rx(&h, &rx);
        CHECK(h.fx.action.kind == PWR_TOUCH_ACT_CREDENTIALS && h.fx.action.arrival_us == rx.arrival_us);
        CHECK(!pwr_touch_action_expired(&h.fx.action, rx.arrival_us));
        CHECK(!pwr_touch_action_expired(&h.fx.action, rx.arrival_us + 399999));
        CHECK(pwr_touch_action_expired(&h.fx.action, rx.arrival_us + 400000));
        CHECK(pwr_touch_action_expired(&h.fx.action, rx.arrival_us + US(30)));
    }
}


/* ---------------------------------------------------------------- HTTP fallback (POST /cmd) */

/* Feeds one raw AA frame to the logic as the HTTP path does (no envelope, no peer, no generation). */
static void h_http(H *h, uint8_t cmd, const uint8_t *body, size_t n, int64_t arrival)
{
    pwr_touch_input_t ev;
    uint8_t f[300];
    size_t fl = pwr_touch_encode_frame(cmd, body, n, f, sizeof(f));
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_TOUCH_EV_HTTP_FRAME;
    memcpy(ev.rx.data, f, fl);
    ev.rx.length = (uint16_t)fl;
    ev.rx.arrival_us = arrival;
    h_event(h, &ev);
}

/* Feeds one GET /get_power contact. */
static void h_contact(H *h, int64_t arrival)
{
    pwr_touch_input_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = PWR_TOUCH_EV_HTTP_CONTACT;
    ev.contact_us = arrival;
    h_event(h, &ev);
}

/* Contract: each cmd-2 selector and value yields the documented owner action (kind and on) over both transports, so a
 * frame delivered over HTTP acts exactly as the same frame in a 05/05 message from the linked peer. Each table row
 * carries the literal expected action kind (1 relay, 2 auto-off, 3 usb1, 4 follow, 7 countdown start, 8 pause,
 * 9 cancel in pwr_touch_action_kind_t) and on value; neither path supplies the expectation.
 * Defect it catches: a selector mapping that differs between the ESP-NOW and HTTP paths, or one that maps a selector
 * to the wrong action (the lost "auto power-off on" of 2026-11-15 came from a missing path).
 * Why no stronger test: the owner action application and the HTTP handler need ESP-IDF, so the shared decision is the
 * deepest point that the host can reach, and no other test compares both transports. */
static void test_http_frame_gives_same_action_as_espnow(void)
{
    const struct { uint8_t sel, val, kind; bool on; } cases[] = {
        {2, 1, 7, false}, {1, 1, 2, true}, {0, 1, 1, true}, {0, 0, 1, false},
        {3, 1, 3, true}, {4, 1, 4, true}, {2, 3, 8, false}, {2, 0, 9, false}};
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        H a, b;
        pwr_touch_rx_t rx;
        uint8_t body[2] = {cases[i].sel, cases[i].val};
        int64_t ta = h_linked(&a, US(0)) + US(1);
        h_init(&b, NULL, US(0)); /* The HTTP side works without any peer. */
        a.now = ta;
        rx_frame(&rx, a.s.generation, ta, 2, body, 2);
        h_rx(&a, &rx);
        h_http(&b, 2, body, 2, ta);
        CHECK(a.fx.action.kind == cases[i].kind && a.fx.action.on == cases[i].on);   /* ESP-NOW path. */
        CHECK(b.fx.action.kind == cases[i].kind && b.fx.action.on == cases[i].on);   /* HTTP path. */
        CHECK(a.fx.diag.reason == PWR_TOUCH_REASON_ADMITTED);
        CHECK(b.fx.diag.reason == PWR_TOUCH_REASON_ADMITTED);
        CHECK(b.fx.action.arrival_us == ta);
    }
    {
        H b;
        uint8_t body[4] = {0x78, 0, 0, 0};
        h_init(&b, NULL, US(0));
        h_http(&b, 4, body, 4, US(1));
        CHECK(b.fx.action.kind == 5 && b.fx.action.seconds == 120);   /* Literal kind 5: duration. */
        h_http(&b, 5, NULL, 0, US(2));
        CHECK(b.fx.action.kind == 6);                                 /* Literal kind 6: energy reset. */
    }
    {
        H b;
        uint8_t body[2] = {2, 1};
        h_init(&b, NULL, US(0));
        h_http(&b, 2, body, 2, US(1));
        CHECK(b.fx.action.kind == 7); /* Literal kind 7: countdown start; the documented 9-byte frame aa 02 02 02 01 60 fc 5a a5. */
    }
}

/* Contract: cmd 3 over HTTP updates the RAM values that the status frame echoes (bytes 48 and 49, raw with the switch bit), for
 * the bed and the nozzle, without an owner action, as over ESP-NOW.
 * Defect it catches: an HTTP path that decodes cmd 3 but drops the limit, so GET /get_power and the next ESP-NOW
 * status keep the old echo. The ESP-NOW cmd 3 test cannot reach the HTTP event. */
static void test_http_cmd3_updates_ram_echo(void)
{
    H h;
    pwr_snapshot_t ep = sample_power();
    pwr_settings_t ec = sample_settings();
    uint8_t ef[67];
    uint8_t b[2];
    h_init(&h, NULL, US(0));
    b[0] = 0; b[1] = 0x28;
    h_http(&h, 3, b, 2, US(1));
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.s.bed_limit_raw == 0x28);
    b[0] = 1; b[1] = 0x65; /* The switch bit is kept. */
    h_http(&h, 3, b, 2, US(2));
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.s.nozzle_limit_raw == 0x65);
    pwr_touch_encode_status(&ep, &ec, h.s.bed_limit_raw, h.s.nozzle_limit_raw, "1.1.1.1", ef, 67);
    CHECK(ef[3 + 48] == 0x28 && ef[3 + 49] == 0x65);
}

/* Contract: power.touch_limits (API.md): the logic keeps a seen-since-boot flag per index, set only by cmd 3 for that
 * index and carried with the raw value in the snapshot, and cmd 3 sets the publish effect when it sets the flag or
 * changes the stored value; an unchanged repeat does not. Over ESP-NOW and over HTTP.
 * Defect it catches: a flag shared by both indexes (a bed value shows a nozzle limit), a flag missing from the snapshot
 * (the UI and Home Assistant keep null), a publish on every repeat (the Touch resends cmd 3 every few seconds, so the
 * state would publish forever), and no publish on a change (the UI stays stale until another event). The echo tests above
 * check the raw bytes only, and no existing test reads fx.publish after cmd 3. */
static void test_cmd3_seen_flags_and_publish(void)
{
    H h;
    pwr_touch_rx_t rx;
    pwr_touch_snapshot_t s;
    uint8_t b[2];
    int64_t t;
    int pass;

    for (pass = 0; pass < 2; pass++) { /* 0: ESP-NOW from the linked peer. 1: HTTP. */
        if (pass == 0) {
            t = h_linked(&h, US(0));
        } else {
            h_init(&h, NULL, US(0));
            t = US(0);
        }
        s = snap(&h);
        CHECK(!s.bed_limit_seen && !s.nozzle_limit_seen && !h.s.bed_limit_seen && !h.s.nozzle_limit_seen);
        b[0] = 0; b[1] = 0x32; /* Bed 25 C, switch off. */
        if (pass == 0) {
            rx_frame(&rx, h.s.generation, h.now, 3, b, 2);
            h_rx(&h, &rx);
        } else {
            h_http(&h, 3, b, 2, t + US(1));
        }
        s = snap(&h);
        CHECK(h.fx.publish && s.bed_limit_seen && s.bed_limit_raw == 0x32 && !s.nozzle_limit_seen); /* First arrival. */
        if (pass == 0) {
            rx_frame(&rx, h.s.generation, h.now, 3, b, 2);
            h_rx(&h, &rx);
        } else {
            h_http(&h, 3, b, 2, t + US(2));
        }
        CHECK(!h.fx.publish); /* Unchanged repeat. */
        b[1] = 0x33;          /* Switch turned on. */
        if (pass == 0) {
            rx_frame(&rx, h.s.generation, h.now, 3, b, 2);
            h_rx(&h, &rx);
        } else {
            h_http(&h, 3, b, 2, t + US(3));
        }
        s = snap(&h);
        CHECK(h.fx.publish && s.bed_limit_raw == 0x33 && !s.nozzle_limit_seen); /* Changed value. */
        b[0] = 1; b[1] = 0x65; /* Nozzle 50 C, switch on. */
        if (pass == 0) {
            rx_frame(&rx, h.s.generation, h.now, 3, b, 2);
            h_rx(&h, &rx);
        } else {
            h_http(&h, 3, b, 2, t + US(4));
        }
        s = snap(&h);
        CHECK(h.fx.publish && s.bed_limit_seen && s.nozzle_limit_seen && s.nozzle_limit_raw == 0x65);
        b[0] = 1; b[1] = 0x00; /* A first value of 0 still counts as seen only if it arrived; here it changes the value. */
        if (pass == 0) {
            rx_frame(&rx, h.s.generation, h.now, 3, b, 2);
            h_rx(&h, &rx);
        } else {
            h_http(&h, 3, b, 2, t + US(5));
        }
        CHECK(h.fx.publish);
    }
    /* A first cmd 3 with value 0 (limit 0, switch off) is a real value: the flag alone publishes it. */
    h_init(&h, NULL, US(0));
    b[0] = 1; b[1] = 0x00;
    h_http(&h, 3, b, 2, US(1));
    s = snap(&h);
    CHECK(h.fx.publish && s.nozzle_limit_seen && s.nozzle_limit_raw == 0 && !s.bed_limit_seen);
}

/* Contract: an HTTP frame is HTTP presence, not link presence. In DISABLED, HELLO, LINKED, and LOST it changes no
 * link state, does not set or refresh last_rx or has_rx, does not restore a lost link, and leaves every effect that
 * talks to the radio empty: no tx, no peer action, no record action, no network request. It records http_last_us and
 * re-evaluates the pause, so a frame in HELLO or LOST clears touch_lost. A poll is a contact with no action;
 * credentials give the action but send no link-up; a malformed frame gives a diagnostic only and is no contact.
 * Defect it catches: routing the frame through the ESP-NOW admission, which would make the Touch look linked while its
 * ESP-NOW path is down and would send ESP-NOW traffic for an HTTP request; and the older behavior that did not count
 * HTTP as presence, which paused a countdown that works over HTTP. No existing test sends a frame outside an
 * envelope, so none checks that the link state stays untouched. */
static void test_http_frame_is_not_link_presence(void)
{
    uint8_t b[2] = {2, 1};
    uint8_t rec[103];
    int64_t t;
    int pass;
    for (pass = 0; pass < 4; pass++) {
        H h;
        pwr_touch_logic_t before;
        bool had_pause; /* HELLO and LOST report touch_lost before the contact. */
        if (pass == 0) { h_init(&h, NULL, US(0)); }
        else if (pass == 1) { h_hello(&h, US(0)); }
        else if (pass == 2) { h_linked(&h, US(0)); }
        else { t = h_linked(&h, US(0)); h_tick(&h, t + US(10)); CHECK(h.s.state == PWR_TOUCH_LOST); }
        had_pause = pass == 1 || pass == 3;
        CHECK(h.s.reported_lost == had_pause);
        before = h.s;
        h.now = US(50);
        h_http(&h, 2, b, 2, US(50));
        CHECK(h.fx.action.kind == PWR_TOUCH_ACT_CD_START);
        CHECK(h.fx.tx_count == 0 && !h.fx.net_valid);
        CHECK(!h.fx.peer.add_peer && !h.fx.peer.add_broadcast && h.fx.peer.remove_count == 0 && !h.fx.peer.remove_broadcast);
        CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE);
        CHECK(h.fx.publish); /* The first contact fills http_last_s. */
        CHECK(!before.have_http && h.s.have_http && h.s.http_last_us == US(50));
        CHECK(h.fx.pause_update == had_pause && (had_pause ? !h.fx.touch_lost : true));
        /* Everything that the ESP-NOW link owns is unchanged: state, receive age, peer, generation, timers. */
        CHECK(h.s.state == before.state && h.s.have_peer == before.have_peer && h.s.has_rx == before.has_rx &&
              h.s.last_rx_us == before.last_rx_us && h.s.generation == before.generation &&
              h.s.net_gen == before.net_gen && h.s.peer_ready == before.peer_ready &&
              memcmp(h.s.peer.addr, before.peer.addr, 6) == 0 && h.s.peer.channel == before.peer.channel);
        h.now = US(51);
        h_http(&h, 1, NULL, 0, US(51));
        CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.fx.tx_count == 0 && h.s.http_last_us == US(51));
        CHECK(!h.fx.pause_update && h.s.state == before.state && h.s.last_rx_us == before.last_rx_us);
        cred_rec(rec, "net-x", "pw-x");
        h.now = US(52);
        h_http(&h, 8, rec, 103, US(52));
        CHECK(h.fx.action.kind == PWR_TOUCH_ACT_CREDENTIALS && h.fx.tx_count == 0 && !h.fx.pause_update);
        CHECK(h.s.http_last_us == US(52) && h.s.state == before.state && h.s.last_rx_us == before.last_rx_us);
    }
    /* An HTTP frame that arrives after the link-loss deadline is due still runs no link timer: the state stays LINKED
     * and nothing is sent. Defect it catches: the HTTP event falling through to the common timer pass, which would mark
     * the link lost or send a keepalive for an HTTP request. The passes above never reach a due deadline. */
    {
        H h;
        uint8_t b2[2] = {2, 1};
        int64_t t2 = h_linked(&h, US(0));
        int64_t rx2 = h.s.last_rx_us;
        h.now = t2 + US(30); /* Past the 10 s loss deadline and several keepalive slots. */
        h_http(&h, 2, b2, 2, h.now);
        CHECK(h.fx.action.kind == PWR_TOUCH_ACT_CD_START && h.fx.tx_count == 0 && !h.fx.net_valid);
        CHECK(h.s.state == PWR_TOUCH_LINKED && h.s.last_rx_us == rx2 && h.s.http_last_us == h.now);
    }
    {
        H h;
        pwr_touch_input_t ev;
        pwr_touch_logic_t before;
        h_linked(&h, US(0));
        before = h.s;
        memset(&ev, 0, sizeof(ev));
        ev.kind = PWR_TOUCH_EV_HTTP_FRAME;
        ev.rx.length = 9;
        memcpy(ev.rx.data, "\xAA\x02\x02\x02\x01\x60\xFC\x5A\xA6", 9); /* Bad tail. */
        h_event(&h, &ev);
        CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.fx.diag.reason == PWR_TOUCH_REASON_FRAME);
        memcpy(ev.rx.data, "\xAA\x02\x02\x02\x01\x61\xFC\x5A\xA5", 9); /* Bad CRC. */
        h_event(&h, &ev);
        CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.fx.diag.reason == PWR_TOUCH_REASON_CRC);
        CHECK(h.fx.tx_count == 0 && memcmp(&before, &h.s, sizeof(before)) == 0);
    }
}

/* Contract: an HTTP contact, a valid POST /cmd frame (the poll included) or a GET /get_power request, makes the Touch
 * reachable, so touch_lost is false while the ESP-NOW link is in HELLO or LOST; 180 s after the last contact the
 * logic timer reports touch_lost true again, and the next contact clears it. The link state never becomes LINKED.
 * Defect it catches: update_pause using the ESP-NOW state alone, so a Touch countdown that started over HTTP paused at
 * once and never switched the relay off (2026-11-21). No existing test feeds an HTTP contact into a bound peer in
 * HELLO or LOST and reads the pause effect, and the pause tests all build the countdown over ESP-NOW. */
static void test_http_contact_clears_pause_in_hello_and_lost(void)
{
    uint8_t b[2] = {2, 1};
    int pass;
    for (pass = 0; pass < 4; pass++) {
        H h;
        int64_t tc;
        bool lost = pass >= 2;          /* 0 and 1: HELLO; 2 and 3: LOST. */
        bool request = (pass & 1) != 0; /* 1 and 3: GET /get_power; 0 and 2: POST /cmd. */
        if (lost) {
            int64_t t = h_linked(&h, US(0));
            h_tick(&h, t + US(10));
            CHECK(h.s.state == PWR_TOUCH_LOST && h.s.reported_lost);
        } else {
            (void)h_hello(&h, US(0));
            CHECK(h.s.state == PWR_TOUCH_HELLO && h.s.reported_lost);
        }
        tc = h.now + US(1);
        h.now = tc;
        if (request) {
            h_contact(&h, tc);
        } else {
            h_http(&h, 2, b, 2, tc);
        }
        CHECK(h.fx.pause_update && !h.fx.touch_lost);                 /* The HTTP contact is presence. */
        CHECK(h.s.state == (lost ? PWR_TOUCH_LOST : PWR_TOUCH_HELLO)); /* But it is not an ESP-NOW link. */
        CHECK(pwr_touch_logic_deadline(&h.s) <= tc + 180000000);             /* Literal 180 s HTTP presence. */
        h_tick(&h, tc + 180000000 - 1);
        CHECK(!h.fx.pause_update && !h.s.reported_lost);              /* Still inside the window. */
        h_tick(&h, tc + 180000000);
        CHECK(h.fx.pause_update && h.fx.touch_lost && h.s.reported_lost); /* The window ended. */
        CHECK(pwr_touch_logic_deadline(&h.s) > tc + 180000000);               /* No expired timer stays due. */
        h.now = tc + 180000000 + 1;
        if (request) {
            h_contact(&h, h.now);
        } else {
            h_http(&h, 1, NULL, 0, h.now);                            /* The poll is a contact too. */
        }
        CHECK(h.fx.pause_update && !h.fx.touch_lost);                 /* A new contact resumes the countdown. */
    }
}

/* Contract: the pause rule holds without a bound peer. A Touch countdown started with an HTTP contact in DISABLED keeps
 * running while contacts arrive, pauses when the 180 s window ends, and resumes on the next contact.
 * Defect it catches: a pause rule that needs a peer or a link, which left a Touch countdown running with no presence
 * at all, or that paused it while GET /get_power kept the Touch reachable (2026-11-21). The pause tests all bind a
 * peer first and the HTTP tests never run the owner countdown logic. */
static void test_http_contact_without_peer_keeps_touch_countdown_running(void)
{
    int pass;
    for (pass = 0; pass < 2; pass++) {
        sim_t s;
        H h;
        int64_t tc;
        uint8_t b[2] = {2, 1};
        sim_new(&s);
        s.cfg.relay_boot = PWR_BOOT_OFF;
        sim_boot(&s, false, false);
        sim_cmd(&s, PWR_CMD_RELAY_SET, PWR_SRC_WEB, true, 0);
        h_init(&h, NULL, s.now);
        tc = s.now + US(1);
        h.now = tc;
        if (pass == 0) {
            h_http(&h, 2, b, 2, tc);
            CHECK(h.fx.action.kind == PWR_TOUCH_ACT_CD_START);
        } else {
            h_contact(&h, tc);
        }
        CHECK(h.s.state == PWR_TOUCH_DISABLED && !h.s.have_peer && !h.s.reported_lost);
        CHECK(pwr_touch_logic_deadline(&h.s) <= tc + 180000000);           /* The expiry is armed without a peer. */
        apply_touch_pause(&s, &h.fx, tc);
        s.now = tc;
        CHECK(sim_cmd(&s, PWR_CMD_COUNTDOWN_START, PWR_SRC_TOUCH, false, 200).status == 200);
        CHECK(s.l.cd == PWR_CD_RUNNING);
        h_tick(&h, tc + US(179));
        apply_touch_pause(&s, &h.fx, tc + US(179));
        CHECK(s.l.cd == PWR_CD_RUNNING && !(s.l.pause_reasons & PWR_PAUSE_TOUCH_LOST));
        h_tick(&h, tc + US(180));
        apply_touch_pause(&s, &h.fx, tc + US(180));
        CHECK(h.fx.pause_update && h.fx.touch_lost && s.l.cd == PWR_CD_PAUSED);
        CHECK(pwr_logic_countdown_left_us(&s.l, tc + US(180)) == US(20));
        h.now = tc + US(181);
        if (pass == 0) {
            h_http(&h, 1, NULL, 0, h.now);
        } else {
            h_contact(&h, h.now);
        }
        apply_touch_pause(&s, &h.fx, h.now);
        CHECK(h.fx.pause_update && !h.fx.touch_lost && s.l.cd == PWR_CD_RUNNING);
    }
}

/* Contract: power.touch carries reachable, a have-HTTP flag, and the HTTP age in tenths; error never holds the lost or
 * channel conflict text while reachable is true; state and channel_conflict keep their ESP-NOW meaning.
 * Defect it catches: state lost, the lost text, and the HA touch_problem sensor on while HTTP works (2026-11-21), and
 * a snapshot without the presence members. No existing test reads reachable, http_age_ds, or the error while a fresh
 * HTTP contact exists. */
static void test_http_presence_snapshot_and_error_suppression(void)
{
    H h;
    pwr_touch_snapshot_t s;
    pwr_touch_net_t n;
    int64_t t;
    int64_t tc;

    h_init(&h, NULL, US(0));
    s = snap(&h);
    CHECK(!s.have_http && !s.reachable && s.error == PWR_TOUCH_ERR_NONE && s.http_age_ds == 0);
    t = h_linked(&h, US(10));
    s = snap(&h);
    CHECK(!s.have_http && s.reachable && s.state == PWR_TOUCH_LINKED); /* Linked is reachable without HTTP. */
    tc = t + US(1);
    h.now = tc;
    h_contact(&h, tc);
    h.now = tc + US(0.3);
    s = snap(&h);
    CHECK(s.have_http && s.reachable && s.http_age_ds == 3 && s.last_rx_age_ds == 13); /* HTTP does not refresh last_rx. */
    /* A conflict while reachable: channel_conflict keeps its meaning, and the error stays empty. */
    n = net_legal(0, true, true, 6);
    n.station_up = true;
    n.station_channel = 11;
    n.conflict = true;
    h_net(&h, n);
    s = snap(&h);
    CHECK(s.channel_conflict && s.reachable && s.error == PWR_TOUCH_ERR_NONE);
    /* The ESP-NOW link drops at last frame + 10 s. The contact is still fresh, so state is lost, reachable true, and
     * no error, exactly the state that broke the pause before the fix. */
    h_tick(&h, h.s.last_rx_us + US(10));
    CHECK(h.s.state == PWR_TOUCH_LOST && !h.s.reported_lost);
    CHECK(pwr_touch_logic_deadline(&h.s) <= tc + 180000000);               /* The expiry survives the loss transition. */
    s = snap(&h);
    CHECK(s.state == PWR_TOUCH_LOST && s.channel_conflict && s.reachable && s.error == PWR_TOUCH_ERR_NONE);
    /* The literal 180 s window: reachable up to its last microsecond, unreachable at the boundary. */
    h_tick(&h, tc + 180000000 - 1);
    s = snap(&h);
    CHECK(s.reachable && s.error == PWR_TOUCH_ERR_NONE);
    /* The window ends: reachable false and the conflict text appears. */
    h_tick(&h, tc + 180000000);
    s = snap(&h);
    CHECK(!s.reachable && s.channel_conflict && s.error == PWR_TOUCH_ERR_CONFLICT);
    /* Without a conflict, the lost text appears instead. */
    n.conflict = false;
    n.station_up = false;
    h_net(&h, n);
    s = snap(&h);
    CHECK(!s.channel_conflict && !s.reachable && s.error == PWR_TOUCH_ERR_LOST);
}

/* Contract: an admitted frame from the bound peer on a new legal channel stores the new channel, issues exactly one
 * record write, and requests the bound mode on that channel. With priority wifi that request keeps a connected station
 * instead of repinning it, so HTTP keeps working.
 * Defect it catches: the stored channel changed only at bind, so after a router channel move the firmware reported a
 * conflict and reconciled a working station back to the old channel (2026-11-21). No existing test sends an admitted
 * peer frame on a channel that differs from the peer record. */
static void test_channel_follow_on_new_legal_channel(void)
{
    H h;
    pwr_touch_rx_t rx;
    pwr_touch_snapshot_t s;
    int64_t t = h_linked(&h, US(0));
    h_net(&h, net_legal(0, true, true, 6));
    h.now = t + US(1);
    rx_make(&rx, PEER, h.s.generation, 11, h.now, 8, 5, NULL, 0); /* Keepalive that the radio saw on channel 11. */
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_LINKED && h.s.peer.channel == 11);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_WRITE && h.fx.record.peer.channel == 11 &&
          memcmp(h.fx.record.peer.addr, PEER, 6) == 0);           /* One write of the new channel. */
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_BOUND && h.fx.net.channel == 11);
    CHECK(h.fx.publish);
    s = snap(&h);
    CHECK(s.channel == 11 && s.have_peer);
    h_done(&h, PWR_TOUCH_DONE_RECORD, true, h.fx.record.generation);
    h.now = t + US(2);
    rx_make(&rx, PEER, h.s.generation, 11, h.now, 8, 5, NULL, 0);
    h_rx(&h, &rx);
    CHECK(h.s.peer.channel == 11 && h.fx.record.kind == PWR_TOUCH_REC_NONE && !h.fx.net_valid); /* No repeat. */
}

/* Contract: channel follow needs a nonzero legal channel and an admitted non-bind-reply message. An illegal channel or
 * missing channel metadata leaves the stored channel alone, and a bind reply uses only the reply path: it sets the
 * candidate channel without a record write.
 * Defect it catches: following any channel, including a stale or unlisted one, which would move the peer record to a
 * channel the radio cannot use; or writing the record before the candidate install. The legal-list admission test
 * covers binding only, and no test checks the reply path against a stray follow. */
static void test_channel_follow_skips_illegal_channel_and_bind_reply(void)
{
    H h;
    pwr_touch_rx_t rx;
    int64_t t = h_linked(&h, US(0));
    h_net(&h, net_legal(0, true, true, 6));
    h.now = t + US(1);
    rx_make(&rx, PEER, h.s.generation, 14, h.now, 8, 5, NULL, 0); /* 14 is not in the legal list 1..13. */
    h_rx(&h, &rx);
    CHECK(h.s.state == PWR_TOUCH_LINKED && h.s.peer.channel == 6);
    CHECK(h.fx.record.kind == PWR_TOUCH_REC_NONE && !h.fx.net_valid);
    h.now = t + US(2);
    rx_make(&rx, PEER, h.s.generation, 0, h.now, 8, 5, NULL, 0); /* No channel metadata. */
    h_rx(&h, &rx);
    CHECK(h.s.peer.channel == 6 && h.fx.record.kind == PWR_TOUCH_REC_NONE && !h.fx.net_valid);
    /* A bind reply on another channel sets the candidate through the reply path only. */
    {
        H b;
        h_hello(&b, US(0));
        b.now = US(0.5);
        h_net(&b, net_legal(0, false, false, 0));
        h_simple(&b, PWR_TOUCH_EV_BIND_START);
        CHECK(b.s.state == PWR_TOUCH_BINDING && b.s.peer.channel == 6);
        b.now = US(1);
        rx_make(&rx, PEER, b.s.generation, 3, b.now, 0, 1, NULL, 0);
        h_rx(&b, &rx);
        CHECK(b.s.state == PWR_TOUCH_HELLO && b.s.peer.channel == 3);
        CHECK(b.fx.record.kind == PWR_TOUCH_REC_NONE); /* The candidate is not durable before its install. */
        CHECK(b.fx.net_valid && b.fx.net.mode == PWR_TOUCH_NET_BOUND && b.fx.net.channel == 3);
    }
}

/* Contract: an AA frame with a command number above 8 is rejected on the HTTP path and on the ESP-NOW path with the
 * unknown-command diagnostic, and a rejected HTTP frame is not a contact; commands 6 and 7 are accepted and ignored.
 * Defect it catches: a parser that accepted any number, so cmd 9 reached the owner over either channel instead of
 * POST /cmd answering pwr_failed (2026-11-21). The codec test decodes frames directly but never runs the command
 * through the two admission paths, and no test uses a large payload with an accepted unknown command. */
static void test_cmd_above_8_rejected_both_channels(void)
{
    H h;
    uint8_t big[20];
    pwr_touch_rx_t rx;
    int64_t t;
    memset(big, 0x42, sizeof(big));
    h_init(&h, NULL, US(0));
    h.now = US(1);
    h_http(&h, 9, big, sizeof(big), US(1));
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.fx.diag.reason == PWR_TOUCH_REASON_UNKNOWN_CMD);
    CHECK(!h.s.have_http); /* A rejected frame is not an HTTP contact. */
    h.now = US(2);
    h_http(&h, 7, big, 3, US(2));
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.fx.diag.reason == PWR_TOUCH_REASON_ADMITTED && h.s.have_http);
    h.now = US(3);
    h_http(&h, 6, big, 3, US(3));
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.fx.diag.reason == PWR_TOUCH_REASON_ADMITTED &&
          h.s.http_last_us == US(3));
    /* ESP-NOW from the linked peer: cmd 9 is rejected without presence refresh; cmd 6 is admitted and refreshes. */
    t = h_linked(&h, US(10));
    h.now = t + US(1);
    rx_frame(&rx, h.s.generation, h.now, 9, big, sizeof(big));
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.fx.diag.reason == PWR_TOUCH_REASON_UNKNOWN_CMD &&
          h.fx.diag.cmd == 9);
    CHECK(h.fx.tx_count == 0 && !h.fx.net_valid && h.s.last_rx_us == t && h.s.state == PWR_TOUCH_LINKED);
    h.now = t + US(2);
    rx_frame(&rx, h.s.generation, h.now, 6, big, 3);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.fx.diag.reason == PWR_TOUCH_REASON_ADMITTED &&
          h.fx.diag.data_len == 3 && h.s.last_rx_us == h.now);
}

int main(void)
{
    RUN(test_envelope_goldens);
    RUN(test_envelope_decode_lengths);
    RUN(test_adf3_vector);
    RUN(test_crc_low_first_and_high_first_rejected);
    RUN(test_crc_corruption_every_position);
    RUN(test_encode_decode_roundtrip);
    RUN(test_cmd1_poll_exact_length);
    RUN(test_cmd2_all_selectors);
    RUN(test_cmd3_scaling_and_low_bit);
    RUN(test_cmd4_duration_boundaries);
    RUN(test_cmd5_energy_reset_shape);
    RUN(test_credentials_decode_and_termination);
    RUN(test_status_offsets);
    RUN(test_status_float_encoding_and_unavailable);
    RUN(test_status_ip_bounded);
    RUN(test_status_limits_and_no_lockout_bits);
    RUN(test_record_codec);
    RUN(test_texts);
    RUN(test_boot_disabled);
    RUN(test_boot_stored_peer_hello);
    RUN(test_boot_peer_install_failure_keeps_record);
    RUN(test_stale_peer_add_completion_ignored);
    RUN(test_hello_fallback_at_exactly_1s);
    RUN(test_first_poll_before_fallback);
    RUN(test_credentials_trigger_linkup);
    RUN(test_hello_retries_every_5s_until_poll);
    RUN(test_keepalive_every_5s_and_poll_reply);
    RUN(test_loss_boundary_exact_and_recovery);
    RUN(test_late_wakes_do_not_burst);
    RUN(test_receive_age_uses_arrival_not_dequeue);
    RUN(test_snapshot_age_rounding);
    RUN(test_commands_become_owner_actions);
    RUN(test_commands_in_hello_and_lost);
    RUN(test_bind_start_effects_and_idempotence);
    RUN(test_bind_waits_for_legal_list);
    RUN(test_bind_dwell_ack_advert_and_cycle);
    RUN(test_bind_advert_waits_for_broadcast_peer);
    RUN(test_bind_advert_late_wake_is_single);
    RUN(test_bind_stale_ack_and_no_step_without_ack);
    RUN(test_bind_dwell_set_failure);
    RUN(test_bind_dwell_failure_with_real_manager_result);
    RUN(test_credential_actions_carry_arrival_and_expire_at_400ms);
    RUN(test_bind_timeout_step_window_195s);
    RUN(test_bind_keep_station_channel_mode);
    RUN(test_bind_order_and_window_follow_legal_list);
    RUN(test_binding_frames_always_produce_diagnostics);
    RUN(test_bind_reply_accept_and_commit);
    RUN(test_bind_commit_failure_retries);
    RUN(test_reply_rejections_leave_state_untouched);
    RUN(test_delayed_old_channel_reply_wins_pending_step);
    RUN(test_stale_generation_after_new_session);
    RUN(test_replacement_timeout_restores_old_peer);
    RUN(test_unbind_then_bind_leaves_no_encrypted_peer);
    RUN(test_replacement_accept_removes_old_peer_after_install);
    RUN(test_candidate_install_failure_restores);
    RUN(test_broadcast_install_failure_aborts_bind);
    RUN(test_local_unbind_from_linked);
    RUN(test_unbind_send_failure_is_best_effort);
    RUN(test_erase_failure_retries_and_tombstone);
    RUN(test_new_bind_cancels_stale_erase);
    RUN(test_remote_unbind_and_malformed);
    RUN(test_unbind_during_binding_and_candidate);
    RUN(test_bind_start_ignored_while_install_in_flight);
    RUN(test_reboot_with_old_durable_record);
    RUN(test_preference_change);
    RUN(test_net_status_publishes_conflict);
    RUN(test_admission_rejections_no_effects);
    RUN(test_rejections_by_state);
    RUN(test_touch_loss_pauses_and_reconnect_resumes);
    RUN(test_touch_cmd_lost_and_ota_combinations);
    RUN(test_unbind_holds_touch_countdown);
    RUN(test_web_and_ha_countdowns_ignore_touch_link);
    RUN(test_relay_off_and_trip_cancel_paused_touch_countdown);
    RUN(test_generated_link_timeline);
    RUN(test_generated_hello_cadence);
    RUN(test_generated_bind_window);
    RUN(test_http_frame_gives_same_action_as_espnow);
    RUN(test_http_cmd3_updates_ram_echo);
    RUN(test_cmd3_seen_flags_and_publish);
    RUN(test_http_frame_is_not_link_presence);
    RUN(test_http_contact_clears_pause_in_hello_and_lost);
    RUN(test_http_contact_without_peer_keeps_touch_countdown_running);
    RUN(test_http_presence_snapshot_and_error_suppression);
    RUN(test_channel_follow_on_new_legal_channel);
    RUN(test_channel_follow_skips_illegal_channel_and_bind_reply);
    RUN(test_cmd_above_8_rejected_both_channels);
    REPORT();
}
