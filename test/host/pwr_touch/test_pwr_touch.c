/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pwr_touch_logic.c and the pwr_touch.c adapter against the decoded stock PWR 1.0.0.1 link layer.
 *
 * Contract: the 12-byte envelope admits only destination magic E0 plus both destinations equal to the station MAC;
 * bytes 3 and 4 never filter; byte 11 declares the body and extra transport bytes are ignored; the source check
 * applies to every state-5 frame. The AA codec uses the actual frame length for the tail and an independent declared length
 * for the CRC and payload. The receive matrix R1 to R7, the send matrix S1 to S7 plus the local unbind, the shared
 * record rate gates, the ten-MAC advertisement list, the ascending cyclic 200 ms bind sweep with a 20 s window, the
 * ten-second loss with 200 ms probes, the 5 s fresh-only keepalive, the 200 ms hello, the deferred immutable status
 * queue of ten frames, the one attempt plus three 5 s status retries, the 60-byte status payload, the 180 s HTTP
 * presence, and the version 2 record with legacy version 1 read are all covered by golden bytes or literal timelines.
 * A replacement sweep restores the selected peer and requests its channel only on timeout. Unbind cancels pending records and
 * reports an erase failure until retry succeeds. Command 8 diagnostics carry no credential bytes.
 * OTA blocks raw records before staging. Otherwise a refused record can replace one awaiting completion.
 * Every expected value and every timing offset is a number written here from products/pwr/API.md and the
 * pwr_touch_logic.h comments, so a changed production constant fails a test. Each adapter test resets the adapter's
 * file-scope state and the driver stubs first, so it passes alone and in any run order.
 *
 * Defect that makes these tests fail: any wire byte at the wrong position, a class or flags filter on receive, an
 * exact transport-length check, a state-5 frame admitted from a MAC other than the peer, a CRC read outside the backing storage, a table that
 * admits a command the stock has no handler for, a reply sent before the driver accepts a record, a loss that leaves
 * state 5 or stops probing, a keepalive after loss, a bind hop on the wrong channel or outside 200 ms, a status reply
 * that changes after dispatch, a retry that blocks the owner or loses the frame, or a record migration that erases a
 * legacy blob. A missing channel on peer recovery, a late write after unbind, false erase success, or a copied SSID also fails.
 *
 * Why no stronger test covers it: the adapter and the link logic drive the real ESP-NOW, NVS, and Wi-Fi drivers, which
 * need ESP-IDF or a device. The pure logic is the whole reachable decision layer; the adapter test drives the real
 * pwr_touch.c against driver stubs at the ESP-NOW, NVS, clock, Wi-Fi, settings, and network-status boundaries. No
 * device trace is available on the host, so literal stock frames are the strongest oracle.
 */
#include <math.h>
#include <string.h>

#include "esp_now.h"
#include "esp_timer.h"
#include "nvs.h"
#include "pd.h"
#include "pwr_test.h"
#include "pwr_touch.h"
#include "pwr_touch_logic.h"

/* The adapter is part of this translation unit so that each adapter test can reset its file-scope state: the product
 * file has no reset entry point and one process starts it once. The link logic stays a separate compiled unit. */
#include "pwr_touch.c"

/* Driver boundary of the real pwr_touch.c, defined in stubs/stubs.c. */
extern int fake_espnow_send_err;
extern int fake_espnow_sent;
extern int fake_espnow_deleted;
extern int fake_espnow_added;
extern int fake_espnow_deinits;
extern esp_now_peer_info_t fake_espnow_peer_last;
extern int fake_espnow_add_err;
extern int fake_espnow_calls;
extern int fake_espnow_status_calls;
extern int64_t fake_now_us;
extern int fake_nvs_erased;
extern int fake_nvs_fail;
extern int fake_nvs_written;
extern uint8_t fake_nvs_blob[128];
extern size_t fake_nvs_len;
extern int fake_net_requests;
extern int fake_net_bind_requests;
extern uint8_t fake_espnow_last[260];
extern size_t fake_espnow_last_len;
extern pd_net_touch_status_t fake_net_status;
extern char fake_settings_ssid[PD_LEN_SSID];
extern char fake_settings_pass[PD_LEN_PASS];
void fake_espnow_complete(esp_now_send_status_t status);
void fake_nvs_seed(const void *blob, size_t len);
void fake_nvs_clear(void);

/* ---------------------------------------------------------------- fixtures */

static const uint8_t OWN[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};   /* Placeholder station address. */
static const uint8_t TOUCH[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x02};  /* Placeholder Touch address. */
static const uint8_t TOUCH2[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x03}; /* Second placeholder Touch address. */
static const uint8_t TOUCH3[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x04}; /* Third placeholder Touch address. */
static const uint8_t BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

/** Test harness: one logic state, a clock, and the effects of the latest call. */
typedef struct {
    pwr_touch_logic_t s;      /**< Logic under test. */
    int64_t now;              /**< Current monotonic time. */
    pwr_touch_effects_t fx;   /**< Effects of the latest call. */
    uint8_t legal_first;      /**< First channel of the current legal range. */
    uint8_t legal_count;      /**< Number of legal channels. */
} H;

static pwr_touch_peer_t mkpeer(const uint8_t *a, uint8_t ch)
{
    pwr_touch_peer_t p;

    memset(&p, 0, sizeof(p));
    memcpy(p.addr, a, 6);
    p.channel = ch;
    return p;
}

/** Builds one AA frame with the tail at the actual end and the CRC at the declared positions. The fixed frame overhead
 * is 7 bytes: head, command, length, two CRC bytes, and the 5A A5 tail. */
static size_t aa_build(uint8_t *out, uint8_t cmd, const uint8_t *payload, uint8_t n, size_t extra)
{
    uint16_t crc;

    out[0] = 0xAA;
    out[1] = cmd;
    out[2] = n;
    if (n != 0) {
        memcpy(out + 3, payload, n);
    }
    crc = pwr_touch_crc16(out + 1, (size_t)n + 2);
    out[3 + n] = (uint8_t)(crc & 0xFFu);
    out[4 + n] = (uint8_t)(crc >> 8);
    memset(out + 5 + n, 0, extra);
    out[5 + n + extra] = 0x5A;
    out[6 + n + extra] = 0xA5;
    return (size_t)n + 7 + extra;
}

/** Builds one received envelope. extra bytes behind the declared body prove that they are ignored. */
static void rx_base(pwr_touch_rx_t *rx, const uint8_t *src, const uint8_t *dst, uint8_t ch, int8_t rssi,
                    uint8_t type, uint8_t state, uint8_t cls, uint8_t flags, const uint8_t *body, size_t n,
                    size_t extra)
{
    memset(rx, 0, sizeof(*rx));
    memcpy(rx->source, src, 6);
    memcpy(rx->destination, dst, 6);
    rx->channel = ch;
    rx->rssi = rssi;
    rx->data[0] = type;
    rx->data[1] = state;
    rx->data[2] = 0xE0; /* The PWR's own magic: the only byte that identifies an inbound message. */
    rx->data[3] = cls;
    rx->data[4] = flags;
    memcpy(rx->data + 5, OWN, 6);
    rx->data[11] = (uint8_t)n;
    if (n != 0) {
        memcpy(rx->data + 12, body, n);
    }
    rx->length = (uint16_t)(12 + n + extra);
}

/** Builds a Touch connect request, 00/01, empty body. */
static void rx_connect(pwr_touch_rx_t *rx, const uint8_t *src)
{
    rx_base(rx, src, OWN, 6, -40, 0, 1, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, NULL, 0, 0);
}

/** Builds a 00/01 with a body: byte 0 selects the advertisement-list append. */
static void rx_connect_body(pwr_touch_rx_t *rx, const uint8_t *src, const uint8_t *body, size_t n)
{
    rx_base(rx, src, OWN, 6, -40, 0, 1, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, body, n, 0);
}

/** Builds a 05/05 that carries one AA frame. */
static void rx_frame_rx(pwr_touch_rx_t *rx, uint8_t cmd, const uint8_t *payload, uint8_t n, size_t extra)
{
    uint8_t f[300];
    size_t fl = aa_build(f, cmd, payload, n, extra);

    rx_base(rx, TOUCH, OWN, 6, -40, 5, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, f, fl, 0);
}

/** Builds a 77-byte peer list body. The stock list holds at most ten MACs. */
static void list_body(uint8_t body[77], const uint8_t macs[][6], uint8_t count)
{
    uint8_t i;

    memset(body, 0, 77);
    body[0] = count;
    for (i = 0; i < count && i < 10; i++) {
        memcpy(body + 1 + i * 6, macs[i], 6);
    }
}

/** Builds a 103-byte record body: SSID[33], password[65], opaque u32, channel. */
static void record_body(uint8_t body[103], const char *ssid, const char *pass, uint8_t channel)
{
    memset(body, 0, 103);
    memcpy(body, ssid, strlen(ssid));
    memcpy(body + 33, pass, strlen(pass));
    body[98] = 0x11;
    body[99] = 0x22;
    body[100] = 0x33;
    body[101] = 0x44;
    body[102] = channel;
}

/** Builds a 03/05 or 04/04 record message. */
static void rx_record(pwr_touch_rx_t *rx, const uint8_t *src, uint8_t type, uint8_t state, int8_t rssi,
                      const uint8_t body[103])
{
    rx_base(rx, src, OWN, 6, rssi, type, state, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, body, 103, 0);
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
    ev.rx.arrival_us = h->now;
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

/** Network status with an ascending legal range. */
static pwr_touch_net_t net_legal(const H *h, uint32_t gen, bool ready, bool ok, uint8_t ch)
{
    pwr_touch_net_t n;
    int i;

    memset(&n, 0, sizeof(n));
    n.generation = gen;
    n.ready = ready;
    n.channel_ok = ok;
    n.channel = ch;
    for (i = 0; i < h->legal_count; i++) {
        n.legal[i] = (uint8_t)(h->legal_first + i);
    }
    n.legal_count = h->legal_count;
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

/** Initializes the logic with an optional stored peer and the station address. */
static void h_init(H *h, const pwr_touch_peer_t *stored, int64_t t, uint8_t first, uint8_t count)
{
    memset(h, 0, sizeof(*h));
    h->legal_first = first;
    h->legal_count = count;
    pwr_touch_logic_init(&h->s, stored, t);
    pwr_touch_logic_set_own(&h->s, OWN);
    h->now = t;
}

/** Boots with a stored peer: broadcast and encrypted peer installed, alive state 5, first keepalive sent. */
static int64_t h_boot_linked(H *h, int64_t t0)
{
    pwr_touch_peer_t p = mkpeer(TOUCH, 6);

    h_init(h, &p, t0, 1, 11);
    h_tick(h, t0);
    CHECK(h->fx.peer.add_broadcast && h->fx.peer.add_peer);
    h_done(h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h->s.generation);
    h_done(h, PWR_TOUCH_DONE_PEER_ADD, true, h->s.generation);
    return t0;
}

/** Runs the bind start from state 0 with an ascending legal range and acknowledges the first hop. */
static void h_bind(H *h, int64_t t0, uint8_t first, uint8_t count)
{
    h_init(h, NULL, t0, first, count);
    h_tick(h, t0);
    h_done(h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h->s.generation);
    h_net(h, net_legal(h, 0, false, false, 0));
    h->now = t0;
    h_simple(h, PWR_TOUCH_EV_BIND_START);
    h_done(h, PWR_TOUCH_DONE_BROADCAST_ADD, true, h->s.generation);
}

/** Acknowledges the current bind hop and returns the advertisement effect. */
static void h_ack_hop(H *h, int64_t t)
{
    h->now = t;
    h_net(h, net_legal(h, h->s.net_gen, true, true, h->s.hop_channel));
}

/** Sends the empty connect from src and completes the encrypted peer install. */
static void h_connect(H *h, const uint8_t *src, int64_t t)
{
    pwr_touch_rx_t rx;

    rx_connect(&rx, src);
    h->now = t;
    h_rx(h, &rx);
    h_done(h, PWR_TOUCH_DONE_PEER_ADD, true, h->s.generation);
}

/** Sends a 04/04 record and completes its application. */
static void h_record(H *h, const uint8_t *src, uint8_t ch108, int8_t rssi, int64_t t, bool accepted)
{
    uint8_t body[103];
    pwr_touch_rx_t rx;

    record_body(body, "home", "secret", ch108);
    rx_record(&rx, src, 4, 4, rssi, body);
    h->now = t;
    h_rx(h, &rx);
    pwr_touch_logic_record_applied(&h->s, accepted, t, &h->fx);
}

/** Links a Touch through bind, connect, record, and acceptance. */
static void h_linked(H *h, int64_t t0)
{
    h_bind(h, t0, 1, 11);
    h_ack_hop(h, t0);
    h_connect(h, TOUCH, t0 + US(0.2));
    h_record(h, TOUCH, 6, -40, t0 + US(0.4), true);
}

static pwr_touch_snapshot_t snap(const H *h)
{
    pwr_touch_snapshot_t s;

    pwr_touch_logic_snapshot(&h->s, h->now, &s);
    return s;
}

static bool fx_tx(const pwr_touch_effects_t *fx, pwr_touch_tx_kind_t kind)
{
    uint8_t i;

    for (i = 0; i < fx->tx_count; i++) {
        if (fx->tx[i].kind == kind) {
            return true;
        }
    }
    return false;
}

/* ---------------------------------------------------------------- P4 AA codec */

/* Contract: the stock encoder and decoder produce the literal Touch frames. The decoder takes the tail from the
 * actual length and the CRC and declared length from byte 2, so a padded frame is accepted. The CRC stays inside the
 * available backing storage.
 * Defect it catches: an exact-length decoder that rejects a stock-padded frame, a CRC read past the supplied bytes,
 * or a CRC/head/tail bug shared by the encoder and decoder.
 * Why no stronger test: the literal frames are the stock oracle; no device trace is available on the host. */
static void test_aa_codec_golden(void)
{
    static const uint8_t poll_frame[7] = {0xAA, 0x01, 0x00, 0x00, 0x20, 0x5A, 0xA5};
    static const uint8_t start_frame[9] = {0xAA, 0x02, 0x02, 0x02, 0x01, 0x60, 0xFC, 0x5A, 0xA5};
    static const uint8_t relay_on[9] = {0xAA, 0x02, 0x02, 0x00, 0x01, 0x61, 0x9C, 0x5A, 0xA5};
    uint8_t f[300];
    uint8_t padded[16];
    pwr_touch_command_t c;
    size_t n;

    n = pwr_touch_encode_frame(2, (const uint8_t[]){2, 1}, 2, f, sizeof(f));
    CHECK(n == 9 && memcmp(f, start_frame, 9) == 0);
    n = pwr_touch_encode_frame(2, (const uint8_t[]){0, 1}, 2, f, sizeof(f));
    CHECK(n == 9 && memcmp(f, relay_on, 9) == 0);
    n = pwr_touch_encode_frame(1, NULL, 0, f, sizeof(f));
    CHECK(n == 7 && memcmp(f, poll_frame, 7) == 0);

    CHECK(pwr_touch_decode_dispatch(start_frame, sizeof(start_frame), sizeof(start_frame), false, &c) == 0);
    CHECK(c.cmd == 2 && c.n == 2 && c.frame_len == 9 && c.kind == PWR_TOUCH_CMD_SET && c.selector == 2 &&
          c.value == 1);
    CHECK(pwr_touch_decode_dispatch(start_frame, sizeof(start_frame), sizeof(start_frame), true, &c) == 0);
    CHECK(pwr_touch_decode_frame(start_frame, sizeof(start_frame), &c) && c.cmd == 2);

    /* A stock-padded frame: declared n = 2, CRC at bytes 5 and 6, tail at the actual end (10 and 11). */
    memcpy(padded, start_frame, 7);
    padded[7] = 0x00;
    padded[8] = 0x00;
    padded[9] = 0x00;
    padded[10] = 0x5A;
    padded[11] = 0xA5;
    CHECK(pwr_touch_decode_dispatch(padded, 12, 12, false, &c) == 0);
    CHECK(c.n == 2 && c.frame_len == 12 && c.selector == 2);
    CHECK(pwr_touch_decode_frame(padded, 12, &c));

    /* Rejections: head, tail, CRC, command above 8, a logical length below the seven-byte minimum, a logical length
     * beyond the supplied storage, and a declared CRC position beyond the supplied storage. */
    memcpy(f, start_frame, 9);
    f[0] = 0x00;
    CHECK(pwr_touch_decode_dispatch(f, 9, 9, false, &c) == -1);
    memcpy(f, start_frame, 9);
    f[8] = 0x00;
    CHECK(pwr_touch_decode_dispatch(f, 9, 9, false, &c) == -1);
    memcpy(f, start_frame, 9);
    f[5] ^= 0xFF;
    CHECK(pwr_touch_decode_dispatch(f, 9, 9, false, &c) == -1);
    memcpy(f, start_frame, 9);
    f[1] = 9;
    CHECK(pwr_touch_decode_dispatch(f, 9, 9, false, &c) == -1);
    CHECK(pwr_touch_decode_dispatch(start_frame, 9, 6, false, &c) == -1); /* Six bytes is below the minimum. */
    CHECK(pwr_touch_decode_dispatch(start_frame, 7, 9, false, &c) == -1); /* Logical length beyond the storage. */
    {   /* A valid minimum-size envelope and tail whose declared 200-byte body puts the CRC outside the seven supplied
         * bytes: only the declared-position guard can reject this row. */
        static const uint8_t short_storage[7] = {0xAA, 0x01, 0xC8, 0x00, 0x00, 0x5A, 0xA5};

        CHECK(pwr_touch_decode_dispatch(short_storage, sizeof(short_storage), sizeof(short_storage), false, &c) == -1);
    }
}

/* Contract: the ESP-NOW table is 1,2,3,4,5,8; the HTTP table is 2,3,4,5,8. Cmd 1 accepts any declared payload
 * length. Cmd 5 carries the actual length for its handler admission and is not forced to n = 0.
 * Defect it catches: a table that admits cmd 0, 6, or 7 over HTTP, an HTTP table with cmd 1, a decoder that rejects
 * a non-empty cmd 1, or a decoder that hides the cmd 5 actual frame length.
 * Why no stronger test: the stock tables are decoded constants; a golden table row is the strongest host oracle. */
static void test_dispatch_tables(void)
{
    uint8_t f[64];
    uint8_t pl[5] = {1, 2, 3, 4, 5};
    pwr_touch_command_t c;
    uint8_t cmd;
    size_t n;

    for (cmd = 0; cmd <= 9; cmd++) {
        n = aa_build(f, cmd, NULL, 0, 0);
        if (cmd == 0 || cmd == 6 || cmd == 7 || cmd == 9) {
            CHECK(pwr_touch_decode_dispatch(f, n, (uint8_t)n, false, &c) == -1);
            CHECK(pwr_touch_decode_dispatch(f, n, (uint8_t)n, true, &c) == -1);
        } else if (cmd == 1) {
            CHECK(pwr_touch_decode_dispatch(f, n, (uint8_t)n, false, &c) == 0);
            CHECK(pwr_touch_decode_dispatch(f, n, (uint8_t)n, true, &c) == -1);
        } else {
            CHECK(pwr_touch_decode_dispatch(f, n, (uint8_t)n, false, &c) == 0);
            CHECK(pwr_touch_decode_dispatch(f, n, (uint8_t)n, true, &c) == 0);
        }
    }
    /* Cmd 1 with a declared payload passes the AA checks and stays a handler candidate. */
    n = aa_build(f, 1, pl, sizeof(pl), 0);
    CHECK(pwr_touch_decode_dispatch(f, n, (uint8_t)n, false, &c) == 0 && c.n == 5 && c.kind == PWR_TOUCH_CMD_POLL);
    /* Cmd 5: the actual length is reported, and a padded cmd 5 remains an AA-valid listed candidate. */
    n = aa_build(f, 5, NULL, 0, 0);
    CHECK(pwr_touch_decode_dispatch(f, n, (uint8_t)n, false, &c) == 0 && c.frame_len == 7);
    n = aa_build(f, 5, NULL, 0, 1);
    CHECK(pwr_touch_decode_dispatch(f, n, (uint8_t)n, false, &c) == 0 && c.frame_len == 8);
}

/* Contract: every outbound envelope carries type/state, magic E1, class CE, the documented flags byte, the
 * destination, and the body length. The advertisement is 89 bytes, the status message 79 bytes, the unbind 14 bytes.
 * Defect it catches: a wrong magic, class, flags, channel byte, body length, or destination.
 * Why no stronger test: the live paths only choose the message kind; the bytes never reach a real radio on the host,
 * so literal encodings are the strongest check. */
static void test_message_goldens(void)
{
    uint8_t out[300];
    uint8_t body[77];
    uint8_t frame[67];
    uint8_t status_pl[60];
    uint8_t exp[16];
    size_t n;

    memset(body, 0, sizeof(body));
    body[0] = 2;
    memcpy(body + 1, TOUCH, 6);
    memcpy(body + 7, TOUCH2, 6);
    n = pwr_touch_encode_message(PWR_TOUCH_TX_ADVERT, 6, BCAST, body, sizeof(body), out, sizeof(out));
    CHECK(n == 89);
    CHECK(memcmp(out, (const uint8_t[]){0x01, 0x01, 0xE1, 0xCE, 0x0F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x4D}, 12) == 0);
    CHECK(memcmp(out + 12, body, sizeof(body)) == 0);

    memcpy(exp, (uint8_t[]){0x04, 0x04, 0xE1, 0xCE, 0x06}, 5);
    memcpy(exp + 5, TOUCH, 6);
    exp[11] = 0;
    n = pwr_touch_encode_message(PWR_TOUCH_TX_HELLO, 6, TOUCH, NULL, 0, out, sizeof(out));
    CHECK(n == 12 && memcmp(out, exp, 12) == 0);
    exp[0] = 0x05;
    exp[1] = 0x05;
    n = pwr_touch_encode_message(PWR_TOUCH_TX_LINKUP, 6, TOUCH, NULL, 0, out, sizeof(out));
    CHECK(n == 12 && memcmp(out, exp, 12) == 0);
    exp[0] = 0x02;
    n = pwr_touch_encode_message(PWR_TOUCH_TX_LIST, 6, TOUCH, NULL, 0, out, sizeof(out));
    CHECK(n == 12 && memcmp(out, exp, 12) == 0);
    exp[0] = 0x08;
    n = pwr_touch_encode_message(PWR_TOUCH_TX_KEEPALIVE, 6, TOUCH, NULL, 0, out, sizeof(out));
    CHECK(n == 12 && memcmp(out, exp, 12) == 0);
    exp[0] = 0x03;
    exp[4] = 0x0F;
    n = pwr_touch_encode_message(PWR_TOUCH_TX_PROBE, 6, TOUCH, NULL, 0, out, sizeof(out));
    CHECK(n == 12 && memcmp(out, exp, 12) == 0);
    exp[0] = 0x04;
    exp[1] = 0x05;
    exp[4] = 0x06;
    exp[11] = 2;
    n = pwr_touch_encode_message(PWR_TOUCH_TX_UNBIND, 6, TOUCH, NULL, 0, out, sizeof(out));
    CHECK(n == 14 && memcmp(out, exp, 12) == 0 && out[12] == 0x5A && out[13] == 0xA5);

    memset(status_pl, 0, sizeof(status_pl));
    CHECK(pwr_touch_encode_frame(1, status_pl, sizeof(status_pl), frame, sizeof(frame)) == 67);
    n = pwr_touch_encode_message(PWR_TOUCH_TX_STATUS, 6, TOUCH, frame, sizeof(frame), out, sizeof(out));
    CHECK(n == 79 && out[0] == 5 && out[1] == 5 && out[4] == 6 && out[11] == 67 && memcmp(out + 12, frame, 67) == 0);

    CHECK(pwr_touch_encode_message(PWR_TOUCH_TX_ADVERT, 6, BCAST, NULL, 0, out, sizeof(out)) == 0);
    CHECK(pwr_touch_encode_message(PWR_TOUCH_TX_HELLO, 6, NULL, NULL, 0, out, sizeof(out)) == 0);
    CHECK(pwr_touch_encode_message(PWR_TOUCH_TX_STATUS, 6, TOUCH, NULL, 0, out, sizeof(out)) == 0);
    CHECK(pwr_touch_encode_message(PWR_TOUCH_TX_NONE, 6, TOUCH, NULL, 0, out, sizeof(out)) == 0);
    CHECK(pwr_touch_encode_message(PWR_TOUCH_TX_ADVERT, 6, BCAST, body, sizeof(body), out, 88) == 0);
}

/* ---------------------------------------------------------------- P1 envelope */

/* Contract: only magic E0 and both destinations equal to the station MAC admit a message. Bytes 3 and 4 are never
 * checked. Byte 11 declares the body, extra transport bytes are ignored, and a declared body that is not present is
 * rejected instead of read.
 * Defect it catches: the old class D8 / flags 01 filter, an exact transport-length equality check, a broadcast
 * transport destination, or a heap overread of an absent body.
 * Why no stronger test: the classifier is pure; the host can present every byte arrangement. */
static void test_envelope_admission(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t body[4] = {0, 0, 0, 0};
    uint8_t frame[16];
    size_t fn;
    int64_t t0;

    t0 = h_boot_linked(&h, 1000);
    /* Arbitrary class and flags are accepted. */
    rx_base(&rx, TOUCH, OWN, 6, -40, 8, 5, 0x55, 0xAA, NULL, 0, 0);
    h.now = t0 + US(1);
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_NONE && h.s.alive);
    /* Wrong magic. */
    rx_base(&rx, TOUCH, OWN, 6, -40, 8, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, NULL, 0, 0);
    rx.data[2] = 0xE1;
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_IDENTITY);
    /* Wrong envelope destination and broadcast transport destination. */
    rx_base(&rx, TOUCH, OWN, 6, -40, 8, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, NULL, 0, 0);
    memcpy(rx.data + 5, TOUCH, 6);
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_DESTINATION);
    rx_base(&rx, TOUCH, BCAST, 6, -40, 8, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, NULL, 0, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_DESTINATION);
    /* A declared body longer than the transport bytes. */
    rx_base(&rx, TOUCH, OWN, 6, -40, 8, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, body, 4, 0);
    rx.length = 14; /* Declares four body bytes but supplies two. */
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_LENGTH);
    /* Extra transport bytes behind the body are ignored, and so is a padded AA frame. */
    fn = aa_build(frame, 2, (const uint8_t[]){2, 1}, 2, 2);
    rx_base(&rx, TOUCH, OWN, 6, -40, 5, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, frame, fn, 7);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_CD_CONTROL && h.fx.action.value == 1);
    /* A linked-state frame from a MAC other than the peer is rejected as a source error: no command, no unbind. */
    fn = aa_build(frame, 2, (const uint8_t[]){2, 1}, 2, 0);
    rx_base(&rx, TOUCH2, OWN, 6, -40, 5, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, frame, fn, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_SOURCE && h.fx.action.kind == PWR_TOUCH_ACT_NONE);
    rx_base(&rx, TOUCH2, OWN, 6, -40, 4, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH,
            (const uint8_t[]){0x5A, 0xA5}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_SOURCE && !h.fx.erase_record);
    CHECK(h.s.wire_state == 5 && h.s.have_peer && memcmp(h.s.peer.addr, TOUCH, 6) == 0);
    /* The same frames from the peer are admitted. */
    rx_base(&rx, TOUCH, OWN, 6, -40, 5, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, frame, fn, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason != PWR_TOUCH_REASON_SOURCE && h.fx.action.kind == PWR_TOUCH_ACT_CD_CONTROL);
    rx_base(&rx, TOUCH, OWN, 6, -40, 4, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH,
            (const uint8_t[]){0x5A, 0xA5}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.erase_record && !h.s.have_peer);
}

/* ---------------------------------------------------------------- P2 receive matrix */

/* Contract: R1 accepts a 00/01 connect from any sender when state != 5, installs the encrypted sender, sets the
 * discovery destination, and enters state 4. A body whose first byte is 1 only appends the sender to the
 * deduplicated ten-entry advertisement list. A connect while state 5 is ignored.
 * Defect it catches: the old global peer source filter, a list body that connects, a duplicate list entry, an
 * eleventh list entry, or a connect during the linked state.
 * Why no stronger test: the stock event 2 handler is a decoded branch; the host checks both branches directly. */
static void test_connect_and_list(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t body[8];
    uint8_t macs[12][6];
    uint8_t i;

    h_bind(&h, 1000, 1, 11);
    CHECK(h.s.wire_state == 1 && h.s.advert[0] == 0);
    body[0] = 1;
    body[1] = 0;
    rx_connect_body(&rx, TOUCH, body, 2);
    h_rx(&h, &rx);
    CHECK(h.s.wire_state == 1 && pwr_touch_logic_list_has(&h.s, TOUCH));
    h_rx(&h, &rx);
    CHECK(h.s.advert[0] == 1); /* Deduplicated. */
    for (i = 0; i < 12; i++) {
        memset(macs[i], 0, sizeof(macs[i])); /* The comparisons below cover all six bytes. */
        macs[i][0] = 0x02;
        macs[i][5] = (uint8_t)(0x10 + i);
        body[0] = 1;
        rx_connect_body(&rx, macs[i], body, 1);
        h_rx(&h, &rx);
    }
    CHECK(h.s.advert[0] == 10);
    /* The tenth slot holds the ninth appended MAC and the eleventh is dropped: a shorter or a longer list limit fails
     * here. The bytes are read directly, not through the list query of the code under test. */
    CHECK(memcmp(h.s.advert + 1, TOUCH, 6) == 0 && memcmp(h.s.advert + 1 + 9 * 6, macs[8], 6) == 0);
    CHECK(memcmp(h.s.advert + 1 + 10 * 6, macs[9], 6) != 0);
    /* An empty connect installs the sender and enters hello. */
    rx_connect(&rx, TOUCH);
    h_rx(&h, &rx);
    CHECK(h.s.wire_state == 4 && h.fx.peer.add_peer && memcmp(h.fx.peer.peer.addr, TOUCH, 6) == 0);
    CHECK(memcmp(h.s.discovery, TOUCH, 6) == 0);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.s.generation);
    CHECK(h.s.wire_state == 4 && fx_tx(&h.fx, PWR_TOUCH_TX_HELLO));
    /* A connect while state 5 changes nothing. */
    h_boot_linked(&h, 2000);
    rx_connect(&rx, TOUCH2);
    h_rx(&h, &rx);
    CHECK(h.s.wire_state == 5 && !h.fx.peer.add_peer);
}

/* Contract: R2 needs a nonzero body of at least 77 bytes, accepts only the stored peer, and sends one empty 02/05
 * list reply when the PWR MAC appears in the list. No reply is sent when the MAC is absent.
 * Defect it catches: the old SHAPE rejection of type 2, an arbitrary list source, or a reply for a list without the
 * station MAC.
 * Why no stronger test: the stock type-2 block is decoded; literal list bodies are the strongest host oracle. */
static void test_list_reply(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t body[77];
    uint8_t macs[2][6];

    h_boot_linked(&h, 1000);
    memcpy(macs[0], OWN, 6);
    memcpy(macs[1], TOUCH2, 6);
    list_body(body, macs, 2);
    rx_base(&rx, TOUCH, OWN, 6, -40, 2, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, body, sizeof(body), 0);
    h_rx(&h, &rx);
    CHECK(fx_tx(&h.fx, PWR_TOUCH_TX_LIST) && h.fx.tx_count == 1);
    /* The source must be the stored peer. */
    rx_base(&rx, TOUCH2, OWN, 6, -40, 2, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, body, sizeof(body), 0);
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_SOURCE && h.fx.tx_count == 0);
    /* No reply when the station is absent from the list. */
    list_body(body, macs + 1, 1);
    rx_base(&rx, TOUCH, OWN, 6, -40, 2, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, body, sizeof(body), 0);
    h_rx(&h, &rx);
    CHECK(h.fx.tx_count == 0);
    /* A list shorter than the 77 bytes that the stock reads is refused, not overread. */
    rx_base(&rx, TOUCH, OWN, 6, -40, 2, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, body, 12, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_LENGTH);
}

/* Contract: R3 in state 5 applies a 103-byte refresh record at most once per 500 ms, with the source as its record MAC
 * and the body as its record.
 * R4 in state 4 needs 103 bytes and RSSI >= -50 dBm, applies at most once per 2 s across admitted senders, sends no
 * link reply by itself, and completes through record_applied. One timestamp gates R3 and R4.
 * Acceptance sends S3 to the record sender, stores the record channel byte 102, replaces the connect candidate,
 * restores the broadcast destination, and arms the first keepalive, which the next tick sends.
 * Defect it catches: a reply before the driver accepts the record, a weak-record acceptance, a per-sender 2 s gate,
 * a duplicated record effect, the receive channel replacing byte 102, or a keepalive lost after a fresh link.
 * Why no stronger test: the stock gates and the record handler are decoded; the host drives both edges exactly. */
static void test_record_matrix(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t body[103];

    h_linked(&h, 1000);
    CHECK(h.s.wire_state == 5);
    record_body(body, "lab", "pw", 11);
    /* Exactly 500 ms after the bind record: the shared gate is inclusive, so this row applies. */
    h.now += 500000;
    rx_record(&rx, TOUCH, 3, 5, -40, body);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_RECORD && h.fx.action.record[102] == 11);
    CHECK(memcmp(h.fx.action.source, TOUCH, 6) == 0 && !fx_tx(&h.fx, PWR_TOUCH_TX_LINKUP));
    /* An immediate repeat is inside the 500 ms window and does nothing. */
    rx_record(&rx, TOUCH, 3, 5, -40, body);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE);
    /* R4 at the -50 dBm boundary and one decibel below it. The connect candidate and the record sender differ, so
     * the link reply proves that the record sender, not the candidate, receives it. */
    h_bind(&h, 5000, 1, 11);
    h_ack_hop(&h, 5000);
    h_connect(&h, TOUCH, 5000 + US(0.2));
    rx_record(&rx, TOUCH2, 4, 4, -51, body);
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_SHAPE && h.fx.action.kind == PWR_TOUCH_ACT_NONE);
    rx_record(&rx, TOUCH2, 4, 4, -50, body);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_RECORD && h.fx.action.record[102] == 11);
    CHECK(memcmp(h.fx.action.source, TOUCH2, 6) == 0);
    /* The 2 s gate is shared: a record from a third admitted sender inside the window does nothing even after its
     * own 500 ms window. A per-sender gate would accept it here. */
    rx_record(&rx, TOUCH3, 4, 4, -50, body);
    h.now += 2000000 - 1;
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE);
    h.now += 1;
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_RECORD);
    /* Refusal keeps state 4 and sends nothing. A later record can still be accepted. */
    pwr_touch_logic_record_applied(&h.s, false, h.now, &h.fx);
    CHECK(h.s.wire_state == 4 && h.fx.tx_count == 0);
    h.now += 2000000;
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_RECORD);
    /* Acceptance sends S3 to the record sender and enters state 5 with a fresh receive time. */
    pwr_touch_logic_record_applied(&h.s, true, h.now, &h.fx);
    CHECK(h.s.wire_state == 5 && fx_tx(&h.fx, PWR_TOUCH_TX_LINKUP));
    CHECK(h.fx.tx[0].kind == PWR_TOUCH_TX_LINKUP && memcmp(h.fx.tx[0].dest, TOUCH3, 6) == 0);
    CHECK(memcmp(h.s.peer.addr, TOUCH3, 6) == 0); /* The accepted record replaces the connect candidate. */
    CHECK(h.s.peer.channel == 11 && h.s.alive && h.s.have_rx && h.s.last_rx_us == h.now);
    CHECK(memcmp(h.s.discovery, BCAST, 6) == 0);
    CHECK(!h.s.keepalive_sent); /* The fresh link arms its first keepalive for the next tick. */
    h_tick(&h, h.now);
    CHECK(fx_tx(&h.fx, PWR_TOUCH_TX_KEEPALIVE));
}

/* Contract: R5 accepts only 04/05 with body 5A A5 in state 5, removes the peer, restores the broadcast peer,
 * clears the list, enters state 0, and erases the saved association without echoing. R7 refreshes the receive time,
 * sets alive, and sends nothing. R6 admits 1 to 229 body bytes and only then dispatches the AA frame: a valid poll
 * frame padded to 229 body bytes still polls, while 230 bytes and an empty body are refused as outer shapes. A shape
 * the stock classifier drops, such as an addressed 08/04, changes no supervision field, while the stock 08/05 empty
 * keepalive restores receive age, alive, and the miss counter. A 05/05 frame in state 4 is admitted by the envelope
 * but never dispatched.
 * Defect it catches: an unbind echo, a state that survives an unbind, an accepted unbind body of another length, a
 * keepalive that produces a reply, an AA dispatch outside state 5, or a classifier-dropped shape that refreshes
 * supervision.
 * Why no stronger test: the stock branches are decoded; state and effects are available directly on the host. */
static void test_unbind_refresh_and_shapes(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t body[4] = {0x5A, 0xA5, 0, 0};
    int64_t stale;

    h_boot_linked(&h, 1000);
    /* Only the two-byte 5A A5 body unbinds: a longer body and wrong bytes leave the link untouched. */
    rx_base(&rx, TOUCH, OWN, 6, -40, 4, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, body, 3, 0);
    h_rx(&h, &rx);
    CHECK(h.s.wire_state == 5 && h.fx.tx_count == 0 && !h.fx.erase_record && !h.fx.peer.remove_count);
    {
        static const uint8_t wrong[2] = {0x5A, 0x00};

        rx_base(&rx, TOUCH, OWN, 6, -40, 4, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, wrong, 2, 0);
        h_rx(&h, &rx);
        CHECK(h.s.wire_state == 5 && !h.fx.erase_record && !h.fx.peer.remove_count);
    }
    rx_base(&rx, TOUCH, OWN, 6, -40, 4, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, body, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.tx_count == 0 && h.fx.erase_record);
    CHECK(h.s.wire_state == 0 && !h.s.have_peer && h.fx.peer.remove_count == 1 && h.fx.peer.add_broadcast);
    /* The same Touch can bind again without a reboot. */
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    CHECK(h.s.wire_state == 1);
    h_ack_hop(&h, 1100);
    h_connect(&h, TOUCH, 1200);
    /* A 05/05 frame in state 4 passes the envelope but is never dispatched to the AA handler. */
    rx_frame_rx(&rx, 1, NULL, 0, 0);
    h.now = 1250;
    h_rx(&h, &rx);
    CHECK(h.s.wire_state == 4 && !h.fx.poll_status && h.fx.action.kind == PWR_TOUCH_ACT_NONE);
    h_record(&h, TOUCH, 6, -40, 1300, true);
    CHECK(h.s.wire_state == 5);
    h_tick(&h, 1300); /* The first keepalive of the fresh link is due at once. */
    CHECK(fx_tx(&h.fx, PWR_TOUCH_TX_KEEPALIVE));
    /* R7 keepalive refreshes and sends nothing. */
    rx_base(&rx, TOUCH, OWN, 6, -40, 8, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, NULL, 0, 0);
    h_rx(&h, &rx);
    CHECK(h.s.alive && h.fx.tx_count == 0);
    /* R6 rejects an empty body and a body of 230 bytes as outer shapes, while 229 admitted bytes reach the AA
     * decoder: a poll frame padded to the upper edge of the window still polls. */
    rx_base(&rx, TOUCH, OWN, 6, -40, 5, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, NULL, 0, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_NONE && h.fx.poll_status == false);
    rx_frame_rx(&rx, 1, NULL, 0, 222); /* A valid poll frame with 222 pad bytes: 229 body bytes. */
    h_rx(&h, &rx);
    CHECK(h.fx.poll_status && h.fx.action.kind == PWR_TOUCH_ACT_NONE);
    rx_frame_rx(&rx, 1, NULL, 0, 223); /* 230 body bytes: over the stock read limit. */
    h_rx(&h, &rx);
    CHECK(!h.fx.poll_status && h.fx.action.kind == PWR_TOUCH_ACT_NONE);
    /* Any admitted frame, even one with a bad AA body, refreshes supervision. */
    h.s.alive = false;
    h.s.have_rx = true;
    h.s.last_rx_us = h.now - 10000000;
    rx_frame_rx(&rx, 1, NULL, 0, 0);
    rx.data[12] = 0; /* Break the AA head only: the outer message stays admitted. */
    h_rx(&h, &rx);
    CHECK(h.s.alive && h.fx.diag.reason == PWR_TOUCH_REASON_UNKNOWN_CMD);
    /* An unsupported type/state shape is not admitted, so a repeated 08/04 cannot keep the link alive. */
    h.s.alive = false;
    h.s.have_rx = true;
    h.s.last_rx_us = h.now - 10000000;
    h.s.probe_strikes = 2;
    h.s.lost_reported = true;
    h.s.probe_due_us = h.now + 200000; /* Keep the probe timer out of this assertion. */
    stale = h.s.last_rx_us;
    h.now += 1000;
    rx_base(&rx, TOUCH, OWN, 6, -40, 8, 4, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, NULL, 0, 0);
    h_rx(&h, &rx);
    CHECK(!h.s.alive && h.s.last_rx_us == stale && h.s.probe_strikes == 2 && h.s.lost_reported);
    /* The stock 08/05 empty keepalive is admitted and refreshes every supervision field. */
    rx_base(&rx, TOUCH, OWN, 6, -40, 8, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, NULL, 0, 0);
    h_rx(&h, &rx);
    CHECK(h.s.alive && h.s.last_rx_us == h.now && h.s.probe_strikes == 0 && !h.s.lost_reported);
}

/* Contract: R6 maps cmd 1 to a poll, cmd 2 selector 2 to the raw control byte (2 is pause, 3 is pause by web), cmd
 * 3 to a raw limit, cmd 4 to a full u32, cmd 5 to an energy reset only at actual length 7, and cmd 8 to the 103-byte
 * credentials. Cmd 0, 6, and 7 have no handler and produce no reply.
 * Defect it catches: the old 1/3/0 countdown projection, a duration range check, a cmd 5 length rule based on n, or
 * a command acknowledgement other than the cmd 1 reply.
 * Why no stronger test: the handler mapping is the whole stock command surface; literal frames exercise it. */
static void test_command_mapping(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t cred[103];
    uint8_t cmd;

    h_boot_linked(&h, 1000);
    rx_frame_rx(&rx, 1, NULL, 0, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.poll_status && h.fx.tx_count == 0 && h.fx.action.kind == PWR_TOUCH_ACT_NONE);
    /* Selector 2 keeps the exact value, including pause 2. */
    rx_frame_rx(&rx, 2, (const uint8_t[]){2, 2}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_CD_CONTROL && h.fx.action.value == 2);
    rx_frame_rx(&rx, 2, (const uint8_t[]){2, 3}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_CD_CONTROL && h.fx.action.value == 3);
    rx_frame_rx(&rx, 2, (const uint8_t[]){2, 9}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_CD_CONTROL && h.fx.action.value == 9);
    /* Switch selectors accept 0 and 1 and produce no effect for a larger value. */
    rx_frame_rx(&rx, 2, (const uint8_t[]){0, 1}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_RELAY && h.fx.action.on);
    rx_frame_rx(&rx, 2, (const uint8_t[]){1, 0}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_AUTO_OFF && !h.fx.action.on);
    rx_frame_rx(&rx, 2, (const uint8_t[]){3, 1}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_USB1 && h.fx.action.on);
    rx_frame_rx(&rx, 2, (const uint8_t[]){4, 1}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_FOLLOW && h.fx.action.on);
    rx_frame_rx(&rx, 2, (const uint8_t[]){0, 2}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && !h.fx.poll_status);
    rx_frame_rx(&rx, 2, (const uint8_t[]){9, 0}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE);
    /* Limits keep the raw byte, including bit 0. */
    rx_frame_rx(&rx, 3, (const uint8_t[]){0, 0x33}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_LIMIT && h.fx.action.selector == 0 && h.fx.action.value == 0x33);
    rx_frame_rx(&rx, 3, (const uint8_t[]){1, 0x65}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_LIMIT && h.fx.action.selector == 1 && h.fx.action.value == 0x65);
    rx_frame_rx(&rx, 3, (const uint8_t[]){2, 0x65}, 2, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE);
    /* Duration is the full u32, including 0 and UINT32_MAX. */
    rx_frame_rx(&rx, 4, (const uint8_t[]){0, 0, 0, 0}, 4, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_DURATION && h.fx.action.seconds == 0);
    rx_frame_rx(&rx, 4, (const uint8_t[]){0xFF, 0xFF, 0xFF, 0xFF}, 4, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_DURATION && h.fx.action.seconds == 0xFFFFFFFFu);
    /* Cmd 5: actual length 7 only. */
    rx_frame_rx(&rx, 5, NULL, 0, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_ENERGY_RESET);
    rx_frame_rx(&rx, 5, NULL, 0, 1);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE);
    /* Cmd 8: 103 bytes of terminated strings. */
    memset(cred, 0, sizeof(cred));
    memcpy(cred, "ssid", 4);
    memcpy(cred + 33, "pass", 4);
    rx_frame_rx(&rx, 8, cred, sizeof(cred), 0);
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_CREDENTIALS && memcmp(h.fx.action.record, cred, sizeof(cred)) == 0);
    /* Commands 0, 6, and 7 are AA-valid but have no handler and no reply. */
    for (cmd = 0; cmd <= 8; cmd++) {
        if (cmd == 0 || cmd == 6 || cmd == 7) {
            rx_frame_rx(&rx, cmd, NULL, 0, 0);
            h_rx(&h, &rx);
            CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.fx.tx_count == 0 && !h.fx.poll_status);
        }
    }
}

/* The owner logs this diagnostic on both transports, even for admitted frames with unusable fields. */
static void test_credential_diagnostics(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t body[103], frame[110];
    const uint8_t empty[16] = {0};

    h_boot_linked(&h, 1000);
    for (int malformed = 0; malformed < 3; malformed++) {
        record_body(body, "private-network", "password", 6);
        if (malformed == 1) {
            memset(body, 's', 33);
        } else if (malformed == 2) {
            memset(body + 33, 'p', 65);
        }
        rx_frame_rx(&rx, 8, body, 103, 0);
        h_rx(&h, &rx);
        CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_ADMITTED && h.fx.diag.cmd == 8 && h.fx.diag.declared_len == 103);
        CHECK(h.fx.diag.data_len == 0 && memcmp(h.fx.diag.data, empty, 16) == 0);
        aa_build(frame, 8, body, 103, 0);
        pwr_touch_logic_http_frame(&h.s, frame, 110, 110, 0, h.now, &h.fx);
        CHECK(h.fx.handler_result == 0 && h.fx.diag.reason == PWR_TOUCH_REASON_ADMITTED && h.fx.diag.cmd == 8);
        CHECK(h.fx.diag.data_len == 0 && memcmp(h.fx.diag.data, empty, 16) == 0);
    }
}

/* ---------------------------------------------------------------- P3 supervision */

/* Contract: boot with a stored peer is stock state 5 with alive true, no hello, a fresh receive baseline, and a
 * first keepalive that is due at once. Ten seconds without admitted traffic clears alive but keeps state 5 and the
 * peer; probes go out every 200 ms with flags 0F; three probes set the lost flag; the keepalive stops. Any admitted
 * traffic restores alive at once. The keepalive carries the current channel in byte 4.
 * Defect it catches: a boot hello, a loss that leaves stored state 5, a lost link that does not project LOST,
 * probes on the wrong cadence or flags, a keepalive after loss, or a probe that clears alive permanently.
 * Why no stronger test: the stock state chart is decoded; the host controls time exactly and sees every effect. */
static void test_supervision(void)
{
    H h;
    pwr_touch_rx_t rx;
    pwr_touch_snapshot_t s;
    int64_t t0;

    t0 = h_boot_linked(&h, 1000);
    CHECK(h.s.wire_state == 5 && h.s.alive && h.s.peer_ready);
    CHECK(fx_tx(&h.fx, PWR_TOUCH_TX_KEEPALIVE));
    CHECK(!fx_tx(&h.fx, PWR_TOUCH_TX_HELLO));
    s = snap(&h);
    CHECK(s.state == PWR_TOUCH_LINKED && s.reachable);
    /* A keepalive every five seconds, then no loss before ten seconds. */
    h_tick(&h, t0 + 5000000 - 1); /* Just under the five-second period: nothing is due. */
    CHECK(h.fx.tx_count == 0);
    h_tick(&h, t0 + 5000000);
    CHECK(fx_tx(&h.fx, PWR_TOUCH_TX_KEEPALIVE) && h.fx.tx[0].kind == PWR_TOUCH_TX_KEEPALIVE);
    CHECK(memcmp(h.fx.tx[0].dest, TOUCH, 6) == 0);
    h_tick(&h, t0 + 10000000 - 1);
    CHECK(h.s.alive && h.fx.tx_count == 0);
    /* Exactly ten seconds after the admitted boot baseline the link clears alive but stays state 5. */
    h_tick(&h, t0 + 10000000);
    CHECK(!h.s.alive && h.s.wire_state == 5 && h.s.have_peer);
    CHECK(fx_tx(&h.fx, PWR_TOUCH_TX_PROBE));
    s = snap(&h);
    CHECK(s.state == PWR_TOUCH_LOST && !s.reachable && s.error == PWR_TOUCH_ERR_LOST);
    /* Probes every 200 ms, three strikes set the lost report. */
    h_tick(&h, h.now + 200000 - 1);
    CHECK(h.fx.tx_count == 0);
    h_tick(&h, h.now + 1);
    CHECK(fx_tx(&h.fx, PWR_TOUCH_TX_PROBE) && h.s.probe_strikes == 2);
    h_tick(&h, h.now + 200000);
    CHECK(h.s.probe_strikes == 3 && h.s.lost_reported);
    /* No keepalive while not alive. */
    h_tick(&h, h.now + 5000000);
    CHECK(!fx_tx(&h.fx, PWR_TOUCH_TX_KEEPALIVE) && fx_tx(&h.fx, PWR_TOUCH_TX_PROBE));
    /* Any admitted message from the peer restores alive and the three-strike flags. */
    rx_base(&rx, TOUCH, OWN, 6, -40, 8, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, NULL, 0, 0);
    h_rx(&h, &rx);
    CHECK(h.s.alive && h.s.wire_state == 5 && h.s.probe_strikes == 0 && !h.s.lost_reported);
    CHECK(snap(&h).reachable);
}

/* Contract: an HTTP contact (a /cmd or /get_power request) counts as Touch presence only when the client MAC address is
 * the bound peer address, also when the ESP-NOW radio is down; another client, an unknown address, or no peer records
 * nothing. Values are literals.
 * Defect it catches: a browser or script that reads /get_power and makes a switched-off Touch look connected, or a peer
 * check that reads the radio-dependent snapshot and drops the real Touch's contacts when ESP-NOW failed to start.
 * Why no stronger test covers it: test_link_projection_table sets have_http directly; only this test feeds contact
 * events through the logic. */
static void test_http_contact_only_from_learned_ip(void)
{
    pwr_touch_logic_t s;
    pwr_touch_input_t in;
    pwr_touch_effects_t fx;
    pwr_touch_snapshot_t snap;
    uint8_t f[16];
    size_t fn;
    const uint32_t ip_a = 0x0100000A; /* 10.0.0.1 in network order. */
    const uint32_t ip_b = 0x0200000A; /* 10.0.0.2 in network order. */

    memset(&s, 0, sizeof(s));
    memset(&in, 0, sizeof(in));
    in.kind = PWR_TOUCH_EV_HTTP_CONTACT;
    in.contact_us = 5000000;
    in.contact_ip = ip_a;
    pwr_touch_logic_event(&s, &in, 5000000, &fx); /* No learned address: nothing counts. */
    CHECK(!s.have_http);
    /* A valid cmd 2 frame from ip A teaches the address after the owner accepts it, and is itself a contact. */
    fn = aa_build(f, 2, (const uint8_t[]){0, 0}, 2, 0);
    pwr_touch_logic_http_frame(&s, f, fn, (uint8_t)fn, ip_a, 6000000, &fx);
    CHECK(!s.http_ip_known && !s.have_http); /* The owner result decides. */
    memset(&fx, 0, sizeof(fx));
    pwr_touch_logic_action_commit(&s, true, &fx);
    CHECK(s.http_ip_known && s.http_ip == ip_a && s.have_http && s.http_present);
    CHECK(s.http_last_us == 6000000 && fx.publish);
    pwr_touch_logic_snapshot(&s, 6000000, &snap);
    CHECK(snap.reachable); /* HTTP presence works without a bound peer. */
    /* Another client and an unknown address never reset the age. */
    in.contact_us = 7000000;
    in.contact_ip = ip_b;
    pwr_touch_logic_event(&s, &in, 7000000, &fx);
    CHECK(s.http_last_us == 6000000);
    pwr_touch_logic_snapshot(&s, 7000000, &snap);
    CHECK(snap.http_age_ds == 10); /* 1.0 s: the other client did not reset the age. */
    in.contact_ip = 0;
    in.contact_us = 8000000;
    pwr_touch_logic_event(&s, &in, 8000000, &fx);
    CHECK(s.http_last_us == 6000000);
    /* The learned address counts. */
    in.contact_ip = ip_a;
    in.contact_us = 9000000;
    pwr_touch_logic_event(&s, &in, 9000000, &fx);
    CHECK(s.http_last_us == 9000000);
    pwr_touch_logic_snapshot(&s, 9000000, &snap);
    CHECK(snap.reachable && snap.http_age_ds == 0);
}
/* Contract: the stored link state is the wire value (0, 1, 4, 5, 6) plus alive (S7); the snapshot projects it to
 * the published state, reachable, and error. LOST is linked and not alive; reachable is a live link or an HTTP
 * contact under 180 s; the lost error shows only while unreachable; error ranks transport, durability, loss, then
 * channel conflict. Every value below is a literal wire state, not a helper result.
 * Defect it catches: a mutated projection (for example linked-and-lost publishing LINKED, gave-up publishing
 * BINDING, or alive leaking into reachable outside LINKED), which would hide a dead Touch from the UI, the
 * indicator, and Home Assistant, or a lost text next to a working HTTP fallback (two published lines that
 * contradict each other). Why no stronger test covers it: the supervision test proves one loss through
 * the timers; only the table pins every stored combination against an independent expectation. */
static void test_link_projection_table(void)
{
    pwr_touch_logic_t s;   /* Stored link state under test. */
    pwr_touch_snapshot_t o; /* Projected snapshot. */

    memset(&s, 0, sizeof(s)); /* Idle, dead: disabled, unreachable, no error. */
    s.wire_state = PWR_LINK_IDLE;
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(o.state == PWR_TOUCH_DISABLED && !o.reachable && o.error == PWR_TOUCH_ERR_NONE);
    memset(&s, 0, sizeof(s)); /* Alive is meaningless outside linked. */
    s.wire_state = PWR_LINK_IDLE;
    s.alive = true;
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(o.state == PWR_TOUCH_DISABLED && !o.reachable && o.error == PWR_TOUCH_ERR_NONE);
    memset(&s, 0, sizeof(s));
    s.wire_state = PWR_LINK_ADVERTISE;
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(o.state == PWR_TOUCH_BINDING && !o.reachable && o.error == PWR_TOUCH_ERR_NONE);
    memset(&s, 0, sizeof(s));
    s.wire_state = PWR_LINK_HELLO;
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(o.state == PWR_TOUCH_HELLO && !o.reachable && o.error == PWR_TOUCH_ERR_NONE);
    memset(&s, 0, sizeof(s));
    s.wire_state = PWR_LINK_LINKED;
    s.alive = true;
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(o.state == PWR_TOUCH_LINKED && o.reachable && o.error == PWR_TOUCH_ERR_NONE);
    memset(&s, 0, sizeof(s)); /* Linked and not alive: LOST, unreachable, lost error. */
    s.wire_state = PWR_LINK_LINKED;
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(o.state == PWR_TOUCH_LOST && !o.reachable && o.error == PWR_TOUCH_ERR_LOST);
    /* Lost over ESP-NOW but an HTTP contact 179.9 s old: reachable, and no lost text, so the two published lines agree. */
    s.have_http = true;
    s.http_last_us = 1000000;
    pwr_touch_logic_snapshot(&s, 1000000 + 179900000, &o);
    CHECK(o.state == PWR_TOUCH_LOST && o.reachable && o.error == PWR_TOUCH_ERR_NONE);
    pwr_touch_logic_snapshot(&s, 1000000 + 180000000, &o); /* 180 s: the window ended. */
    CHECK(o.state == PWR_TOUCH_LOST && !o.reachable && o.error == PWR_TOUCH_ERR_LOST);
    memset(&s, 0, sizeof(s)); /* Gave up: disabled like never bound. */
    s.wire_state = PWR_LINK_GAVE_UP;
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(o.state == PWR_TOUCH_DISABLED && !o.reachable && o.error == PWR_TOUCH_ERR_NONE);
    memset(&s, 0, sizeof(s)); /* Transport faults outrank the link projection. */
    s.wire_state = PWR_LINK_LINKED;
    s.alive = true;
    s.transport_error = true;
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(o.state == PWR_TOUCH_LINKED && o.reachable && o.error == PWR_TOUCH_ERR_TRANSPORT);
    memset(&s, 0, sizeof(s)); /* A pending record write outranks loss. */
    s.wire_state = PWR_LINK_LINKED;
    s.persist_pending = true;
    s.have_saved = true;
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(o.state == PWR_TOUCH_LOST && !o.reachable && o.error == PWR_TOUCH_ERR_PERSIST);
    memset(&s, 0, sizeof(s)); /* A pending erase without a saved peer reports erase. */
    s.wire_state = PWR_LINK_LINKED;
    s.persist_pending = true;
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(o.state == PWR_TOUCH_LOST && !o.reachable && o.error == PWR_TOUCH_ERR_ERASE);
    memset(&s, 0, sizeof(s)); /* A station on another channel than the stored Touch channel is a conflict. */
    s.wire_state = PWR_LINK_HELLO;
    s.have_peer = true;
    s.peer.channel = 6;
    s.station_up = true;
    s.station_channel = 11;
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(o.channel_conflict && o.state == PWR_TOUCH_HELLO && !o.reachable && o.error == PWR_TOUCH_ERR_CONFLICT);
    s.station_channel = 6; /* The station and the Touch now share the channel. */
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(!o.channel_conflict && o.error == PWR_TOUCH_ERR_NONE);
    s.station_channel = 11;
    s.station_up = false; /* No association: no conflict. */
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(!o.channel_conflict && o.error == PWR_TOUCH_ERR_NONE);
    memset(&s, 0, sizeof(s));
    s.wire_state = PWR_LINK_LINKED;
    s.alive = true;
    s.have_peer = true;
    s.peer.channel = 6;
    s.station_up = true;
    s.station_channel = 11;
    pwr_touch_logic_snapshot(&s, 1000000, &o);
    CHECK(o.channel_conflict && o.state == PWR_TOUCH_LINKED && o.reachable && o.error == PWR_TOUCH_ERR_NONE);
}

/* Contract: the local unbind sends exactly one 04/05 with body 5A A5 before the peer is removed, and a second
 * request is idempotent. A TX failure cannot restore the association. The saved record is erased.
 * Defect it catches: an unbind that is not sent, a repeated unbind frame, or an unbind that leaves the peer.
 * Why no stronger test: the message bytes are covered by test_message_goldens; this test covers the count and the
 * state transition. */
static void test_local_unbind(void)
{
    H h;
    pwr_touch_snapshot_t s;

    h_boot_linked(&h, 1000);
    h_simple(&h, PWR_TOUCH_EV_UNBIND);
    CHECK(h.fx.tx_count == 1 && h.fx.tx[0].kind == PWR_TOUCH_TX_UNBIND);
    CHECK(h.s.wire_state == 0 && !h.s.have_peer && h.fx.erase_record);
    CHECK(snap(&h).state == PWR_TOUCH_DISABLED);
    h_simple(&h, PWR_TOUCH_EV_UNBIND);
    CHECK(h.fx.tx_count == 0 && !h.fx.erase_record);
    s = snap(&h);
    CHECK(!s.have_peer && s.state == PWR_TOUCH_DISABLED);
}

/* ---------------------------------------------------------------- P11 bind */

/* Contract: event 0 is accepted in states 0, 1, 5, and 6 and ignored in state 4. A repeated start in state 1 clears
 * the list and restarts the 20 s timer. State 1 walks the country list in ascending cyclic order, one 200 ms hop per
 * channel, sends no frame on a failed hop, and ends in state 6 if there was no previous peer. The advertisement
 * body is count plus up to ten deduplicated MACs and a zero tail.
 * Defect it catches: the old 1/6/11-first dwell, a 15 s dwell, a 120 s window, a hop on an unacknowledged channel, a
 * window that installs a peer without a previous bind, or a state 4 restart.
 * Why no stronger test: the stock event 0 and state 1 branches are decoded; the host steps the exact timeline. */
static void test_bind_sweep(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t body[3] = {1, 0, 0};
    pwr_touch_peer_t p;
    int64_t start;

    h_bind(&h, 1000, 3, 3);
    start = h.now;
    CHECK(h.s.wire_state == 1 && h.s.hop_channel == 3 && h.s.advert[0] == 0);
    CHECK(h.s.bind_deadline_us == start + 20000000);
    /* No advertisement before the hop is acknowledged. */
    h_tick(&h, start + 100);
    CHECK(!fx_tx(&h.fx, PWR_TOUCH_TX_ADVERT));
    h_ack_hop(&h, start);
    CHECK(fx_tx(&h.fx, PWR_TOUCH_TX_ADVERT));
    /* One advertisement per 200 ms on the acknowledged channel, then the next ascending hop. */
    h_tick(&h, start + 200000 - 1);
    CHECK(!fx_tx(&h.fx, PWR_TOUCH_TX_ADVERT) && h.s.hop_channel == 3);
    h_tick(&h, start + 200000);
    CHECK(h.s.hop_channel == 4 && h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_BIND);
    CHECK(!fx_tx(&h.fx, PWR_TOUCH_TX_ADVERT)); /* No frame on an unacknowledged channel. */
    h_ack_hop(&h, start + 200000);
    CHECK(fx_tx(&h.fx, PWR_TOUCH_TX_ADVERT));
    h_tick(&h, start + 400000);
    CHECK(h.s.hop_channel == 5);
    h_ack_hop(&h, start + 400000);
    h_tick(&h, start + 600000);
    CHECK(h.s.hop_channel == 3); /* Ascending cyclic wrap. */
    h_ack_hop(&h, start + 600000);
    /* A failed hop sends nothing and waits for the next 200 ms tick before the following channel. */
    h_tick(&h, start + 800000);
    h_net(&h, net_legal(&h, h.s.net_gen, false, false, 4));
    CHECK(!fx_tx(&h.fx, PWR_TOUCH_TX_ADVERT) && h.s.hop_channel == 4);
    h_tick(&h, start + 1000000);
    CHECK(h.s.hop_channel == 5);
    /* A list entry travels in the next advertisement body. */
    rx_base(&rx, TOUCH2, OWN, 6, -40, 0, 1, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, body, 2, 0);
    h_rx(&h, &rx);
    CHECK(pwr_touch_logic_list_has(&h.s, TOUCH2));
    h_ack_hop(&h, start + 1000000);
    CHECK(fx_tx(&h.fx, PWR_TOUCH_TX_ADVERT) && h.s.advert[0] == 1 && memcmp(h.s.advert + 1, TOUCH2, 6) == 0);
    /* A repeated start restarts the timer and clears the list. */
    memset(&p, 0, sizeof(p));
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    CHECK(h.s.advert[0] == 0 && h.s.bind_deadline_us == start + 1000000 + 20000000);
    CHECK(h.s.hop_channel == 3);
    /* The 20 s window ends in state 6 with a release and no old peer restore. One microsecond earlier it stays open. */
    h_tick(&h, start + 1000000 + 20000000 - 1);
    CHECK(h.s.wire_state == 1);
    h_tick(&h, start + 1000000 + 20000000);
    CHECK(h.s.wire_state == 6 && h.s.have_peer == false && h.fx.peer.add_broadcast);
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_RELEASE && h.fx.net.channel == 0);
    CHECK(snap(&h).state == PWR_TOUCH_DISABLED);
    /* Event 0 is ignored during hello. */
    h_bind(&h, 30000, 1, 11);
    h_ack_hop(&h, 30000);
    h_connect(&h, TOUCH, 30000 + US(0.2));
    CHECK(h.s.wire_state == 4);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    CHECK(h.s.wire_state == 4);
}

/* A timed-out sweep must restore the last successfully applied 03/05 channel, not the original bind channel.
 * Only this test interleaves the record completion with the start of a replacement sweep. */
static void test_sweep_after_refresh(void)
{
    for (unsigned order = 0; order < 2; ++order) {
        for (unsigned accepted = 0; accepted < 2; ++accepted) {
            H h;
            pwr_touch_rx_t rx;
            pwr_touch_record_stage_t stage = {0};
            pwr_touch_stage_out_t out;
            uint8_t body[103];
            h_boot_linked(&h, 1000);
            record_body(body, "home", "pw", 11);
            rx_record(&rx, TOUCH, 3, 5, -40, body);
            h_rx(&h, &rx);
            CHECK(h.fx.action.kind == PWR_TOUCH_ACT_RECORD);
            pwr_touch_record_from_body(&stage.rec, h.fx.action.source, h.fx.action.record);
            stage.rec_valid = true;
            if (order == 0) {
                h_simple(&h, PWR_TOUCH_EV_BIND_START);
            }
            pwr_touch_record_stage(&h.s, &stage, accepted, h.now, &h.fx, &out);
            if (order == 1) {
                h_simple(&h, PWR_TOUCH_EV_BIND_START);
            }
            h_tick(&h, 20001000);
            CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_RELEASE);
            CHECK(h.fx.net.channel == (accepted ? 11 : 6));
        }
    }
}

/* Only a sweep without a reply restores the previous peer. A failed hello still removes the candidate. */
static void test_replacement_sweep(void)
{
    H h;
    pwr_touch_rx_t rx;
    pwr_touch_snapshot_t s;

    h_boot_linked(&h, 1000);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    s = snap(&h);
    CHECK(s.state == PWR_TOUCH_BINDING && s.have_peer && memcmp(s.peer, TOUCH, 6) == 0);
    CHECK(h.fx.peer.remove_count == 1 && memcmp(h.fx.peer.remove[0], TOUCH, 6) == 0 && !h.fx.peer.add_peer);
    h.now += 500000;
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    h_tick(&h, 20500999);
    CHECK(snap(&h).state == PWR_TOUCH_BINDING && !h.fx.peer.add_peer);
    h_tick(&h, 20501000);
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_RELEASE && !h.fx.erase_record);
    CHECK(h.fx.net.channel == 6);
    CHECK(h.fx.peer.add_peer && memcmp(h.fx.peer.peer.addr, TOUCH, 6) == 0 && h.fx.peer.peer.channel == 6);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.s.generation);
    CHECK(snap(&h).state == PWR_TOUCH_LOST && fx_tx(&h.fx, PWR_TOUCH_TX_PROBE));
    rx_frame_rx(&rx, 1, NULL, 0, 0);
    h_rx(&h, &rx);
    CHECK(snap(&h).state == PWR_TOUCH_LINKED && h.fx.poll_status);

    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    h_connect(&h, TOUCH2, 21000000);
    h_record(&h, TOUCH2, 11, -40, 21500000, true);
    s = snap(&h);
    CHECK(s.state == PWR_TOUCH_LINKED && s.have_peer && memcmp(s.peer, TOUCH2, 6) == 0);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    h_tick(&h, 41500000);
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_RELEASE && h.fx.net.channel == 11);
    CHECK(h.fx.peer.add_peer && memcmp(h.fx.peer.peer.addr, TOUCH2, 6) == 0 && h.fx.peer.peer.channel == 11);
    h_done(&h, PWR_TOUCH_DONE_PEER_ADD, true, h.s.generation);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    h_simple(&h, PWR_TOUCH_EV_UNBIND);
    CHECK(h.fx.erase_record && h.fx.tx_count == 0 && !snap(&h).have_peer);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    h_tick(&h, 61500000);
    CHECK(snap(&h).state == PWR_TOUCH_DISABLED && !h.fx.peer.add_peer);

    h_boot_linked(&h, 1000);
    h_simple(&h, PWR_TOUCH_EV_BIND_START);
    h_connect(&h, TOUCH2, 2000);
    h_tick(&h, 20002000);
    CHECK(snap(&h).state == PWR_TOUCH_DISABLED && !snap(&h).have_peer && !h.fx.peer.add_peer);
}

/* Contract: an unacknowledged bind hop adds no deadline; the hop waits for the network manager, not the clock.
 * Defect it catches: a past hop_due_us returned while hop_wait_ack holds the hop, so the owner wakes at once in a
 * loop until the manager answers.
 * Why no stronger test: test_bind_sweep drives the hop timeline through ticks and never reads the deadline. */
static void test_deadline_skips_gated_hop(void)
{
    H h;

    h_bind(&h, 1000, 3, 3);
    h_tick(&h, 1000 + 200000 + 50);
    CHECK(h.s.hop_wait_ack && h.s.hop_due_us < 1000 + 200000 + 50);
    CHECK(pwr_touch_logic_deadline(&h.s) == 1000 + 20000000);
}

/* Contract: the empty 00/01 connect requires both destinations to be the station MAC (a broadcast transport
 * destination is rejected). The hello goes out within one 200 ms tick and then every 200 ms, with the channel in
 * byte 4. The hello round ends after 20 s in state 6 with the candidate removed. A refused record sends no S3.
 * Defect it catches: a broadcast connect, a hello at the old 5 s cadence, a hello round without a timeout, or a
 * link reply on a refusal.
 * Why no stronger test: the stock hello branch and window are decoded; the host sees the exact transmit timeline. */
static void test_hello_round(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t body[103];
    int64_t t0 = 1000;

    h_bind(&h, t0, 1, 11);
    h_ack_hop(&h, t0);
    rx_base(&rx, TOUCH, BCAST, 6, -40, 0, 1, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, NULL, 0, 0);
    h_rx(&h, &rx);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_DESTINATION && h.s.wire_state == 1);
    h_connect(&h, TOUCH, t0 + US(0.1));
    CHECK(h.s.wire_state == 4 && memcmp(h.s.discovery, TOUCH, 6) == 0);
    CHECK(fx_tx(&h.fx, PWR_TOUCH_TX_HELLO));
    CHECK(h.s.bind_deadline_us == t0 + 100000 + 20000000);
    h_tick(&h, t0 + 100000 + 200000 - 1);
    CHECK(!fx_tx(&h.fx, PWR_TOUCH_TX_HELLO));
    h_tick(&h, t0 + 100000 + 200000);
    CHECK(fx_tx(&h.fx, PWR_TOUCH_TX_HELLO));
    /* A refused record keeps the hello round and sends no link reply. */
    record_body(body, "home", "secret", 6);
    rx_record(&rx, TOUCH, 4, 4, -40, body);
    h_rx(&h, &rx);
    pwr_touch_logic_record_applied(&h.s, false, h.now, &h.fx);
    CHECK(h.s.wire_state == 4 && h.fx.tx_count == 0);
    /* The timeout removes the candidate and restores the broadcast peer. One microsecond earlier the round stays. */
    h_tick(&h, t0 + 100000 + 20000000 - 1);
    CHECK(h.s.wire_state == 4);
    h_tick(&h, t0 + 100000 + 20000000);
    CHECK(h.s.wire_state == 6 && !h.s.have_peer && h.fx.peer.remove_count == 1 && h.fx.peer.add_broadcast);
    CHECK(h.fx.net_valid && h.fx.net.mode == PWR_TOUCH_NET_RELEASE);
}

/* Contract: a command that the other transport applied within 500 ms is answered with success and no action, while
 * the same command twice on one transport applies twice and a repeat outside the window applies again.
 * Defect it catches: a missing or same-transport dedup that applies a Touch command twice, or a permanent match that
 * swallows a genuine repeat. Why no stronger test: the logic is the whole decision layer; both entry points are the
 * real ones the owner and the adapter call. */
static void test_cross_transport_duplicate(void)
{
    H h;
    pwr_touch_rx_t rx;
    static const uint8_t secs[4] = {0x78, 0x56, 0x34, 0x12}; /* 0x12345678 seconds. */
    uint8_t f[16];
    size_t fn;

    h_linked(&h, 1000000); /* The accepted record leaves h.now at 1400000: the ESP-NOW command arrives there. */
    fn = aa_build(f, 4, secs, 4, 0);
    rx_frame_rx(&rx, 4, secs, 4, 0);
    h_rx(&h, &rx); /* ESP-NOW at 1400000. */
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_DURATION && h.fx.action.seconds == 0x12345678);
    memset(&h.fx, 0, sizeof(h.fx));
    pwr_touch_logic_action_commit(&h.s, true, &h.fx); /* The owner applied it: the key is stored. */
    /* The same frame over HTTP exactly 500 ms later is a duplicate: success, no action, and the cutoff itself is
     * inclusive. */
    pwr_touch_logic_http_frame(&h.s, f, fn, (uint8_t)fn, 0x0100000A, 1900000, &h.fx);
    CHECK(h.fx.handler_result_valid && h.fx.handler_result == 0 && h.fx.action.kind == PWR_TOUCH_ACT_NONE);
    CHECK(h.fx.diag.reason == PWR_TOUCH_REASON_DUPLICATE);
    /* One microsecond outside the window it applies again. */
    pwr_touch_logic_http_frame(&h.s, f, fn, (uint8_t)fn, 0x0100000A, 1900001, &h.fx);
    CHECK(h.fx.handler_result == 0 && h.fx.action.kind == PWR_TOUCH_ACT_DURATION &&
          h.fx.action.seconds == 0x12345678);
    pwr_touch_logic_action_commit(&h.s, true, &h.fx); /* Stored with the HTTP transport. */
    /* Two identical ESP-NOW frames both apply: the suppression is cross-transport only. */
    h.now = 2550001;
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_DURATION);
    pwr_touch_logic_action_commit(&h.s, true, &h.fx);
    h.now = 2551000;
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_DURATION);
}

/* Contract: an HTTP frame whose handler result is -1 teaches no address and records no contact. Defect it catches:
 * learning the address before the handler admission, so a refused frame makes the Touch reachable. Why no stronger
 * test: the HTTP entry point is the real logic call. */
static void test_http_mapping_failure_learns_nothing(void)
{
    pwr_touch_logic_t s;
    pwr_touch_effects_t fx;
    uint8_t f[16];
    size_t fn;

    memset(&s, 0, sizeof(s));
    pwr_touch_logic_init(&s, NULL, 0);
    pwr_touch_logic_set_own(&s, OWN);
    fn = aa_build(f, 3, (const uint8_t[]){2, 0}, 2, 0); /* Cmd 3 selector 2: handler result -1. */
    pwr_touch_logic_http_frame(&s, f, fn, (uint8_t)fn, 0x0100000A, 1000, &fx);
    CHECK(fx.handler_result_valid && fx.handler_result == -1 && fx.action.kind == PWR_TOUCH_ACT_NONE);
    pwr_touch_logic_action_commit(&s, false, &fx);
    CHECK(!s.have_http && !s.http_ip_known);
}

/* Contract: an action whose owner result is a refusal stores no duplicate key and learns no HTTP address, so the
 * copy on the other transport still applies; an accepted action stores the key and learns the address, so a copy on
 * the other transport within 500 ms is suppressed.
 * Defect it catches: bookkeeping before the owner result, which drops a command that no copy applied, or a refusal
 * that still teaches the HTTP address.
 * Why no stronger test: both entry points are the real logic calls that the adapter and the HTTP route use. */
static void test_action_commit_requires_acceptance(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t f[16];
    size_t fn;

    h_linked(&h, 1000000); /* The accepted record leaves h.now at 1400000. */
    fn = aa_build(f, 2, (const uint8_t[]){0, 1}, 2, 0); /* Relay on. */
    /* A valid HTTP action that the owner refuses teaches no address and stores no key. */
    pwr_touch_logic_http_frame(&h.s, f, fn, (uint8_t)fn, 0x0100000A, 1400000, &h.fx);
    CHECK(h.fx.handler_result == 0 && h.fx.action.kind == PWR_TOUCH_ACT_RELAY && h.fx.action.on);
    pwr_touch_logic_action_commit(&h.s, false, &h.fx);
    CHECK(!h.s.http_ip_known);
    /* The ESP-NOW copy at the inclusive window edge still applies: the refusal stored no key. */
    rx_frame_rx(&rx, 2, (const uint8_t[]){0, 1}, 2, 0);
    h.now = 1900000;
    h_rx(&h, &rx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_RELAY && h.fx.diag.reason != PWR_TOUCH_REASON_DUPLICATE);
    pwr_touch_logic_action_commit(&h.s, true, &h.fx);
    /* The accepted action stored the key: the HTTP copy one microsecond later is a duplicate. */
    pwr_touch_logic_http_frame(&h.s, f, fn, (uint8_t)fn, 0x0100000A, 1900001, &h.fx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_NONE && h.fx.diag.reason == PWR_TOUCH_REASON_DUPLICATE);
    /* An accepted HTTP action does learn its address. */
    pwr_touch_logic_http_frame(&h.s, f, fn, (uint8_t)fn, 0x0100000A, 2900000, &h.fx);
    CHECK(h.fx.action.kind == PWR_TOUCH_ACT_RELAY);
    pwr_touch_logic_action_commit(&h.s, true, &h.fx);
    CHECK(h.s.http_ip_known && h.s.http_ip == 0x0100000A);
}

/* Contract: while an accepted record waits for the network to apply it (for example while a firmware upload holds the
 * radio), the hello round does not time out; the completion then links the Touch. After a failed completion the 20 s
 * timeout runs.
 * Defect it catches: a hello timeout during the wait that drops the candidate, so the later completion finds nothing
 * pending and pairing never completes.
 * Why no stronger test: test_hello_round covers a refusal that completes at once; only this test lets the deadline pass
 * while the completion is still outstanding. */
static void test_record_wait_holds_hello_timeout(void)
{
    H h;
    pwr_touch_rx_t rx;
    uint8_t body[103];
    int64_t late;

    h_bind(&h, 1000, 1, 11);
    h_ack_hop(&h, 1000);
    h_connect(&h, TOUCH, 1100);
    record_body(body, "home", "secret", 11);
    rx_record(&rx, TOUCH, 4, 4, -40, body);
    h_rx(&h, &rx);
    late = h.s.bind_deadline_us + US(60); /* The network applies the record a minute after the window. */
    h_tick(&h, late);
    CHECK(h.s.wire_state == 4 && h.s.have_peer);
    pwr_touch_logic_record_applied(&h.s, true, late, &h.fx);
    CHECK(h.s.wire_state == 5 && h.fx.tx[0].kind == PWR_TOUCH_TX_LINKUP);
    /* A failed completion after the window lets the timeout end the round at once. */
    h_bind(&h, 1000, 1, 11);
    h_ack_hop(&h, 1000);
    h_connect(&h, TOUCH, 1100);
    h_rx(&h, &rx);
    h_tick(&h, late);
    CHECK(h.s.wire_state == 4);
    pwr_touch_logic_record_applied(&h.s, false, late, &h.fx);
    h_tick(&h, late);
    CHECK(h.s.wire_state == 6 && !h.s.have_peer);
}

/* ---------------------------------------------------------------- P7 status */

static void expect_f32(uint8_t *p, float v)
{
    uint32_t bits;

    memcpy(&bits, &v, sizeof(bits));
    CHECK(p[0] == (uint8_t)(bits & 0xFFu));
    CHECK(p[1] == (uint8_t)((bits >> 8) & 0xFFu));
    CHECK(p[2] == (uint8_t)((bits >> 16) & 0xFFu));
    CHECK(p[3] == (uint8_t)((bits >> 24) & 0xFFu));
}

/* Contract: status bytes 0 to 59 are exactly the stock assembly: the 0x42 word bits, the 16-byte station IP,
 * zero gaps, five bit-exact float32 values, the live GPIO bytes, the raw control byte, the raw limits, and the
 * stored duration and time left. The frame is exactly 67 bytes.
 * Defect it catches: the old relay byte 0, a mapped countdown byte, a recomputed time left, a finite-value
 * normalization, or a wrong little-endian order.
 * Why no stronger test: the stock builder is decoded byte by byte; this test pins every offset with literal values. */
static void test_status_encoder(void)
{
    pwr_touch_status_t st;
    uint8_t out[67];
    uint8_t ip[16] = {'1', '9', '2', '.', '1', '6', '8', '.', '3', '.', '7', '1', 0, 0, 0, 0};
    float f[5] = {230.5f, 1.25f, 345.75f, 0.0012f, 50.0f};
    /* Swapped words, as pwr_meter_stock_word supplies them: raw 8000/0002/0004/8006/0000. */
    uint16_t words[5] = {0x0080, 0x0200, 0x0400, 0x0680, 0x0000};
    uint8_t bytes[5] = {1, 2, 4, 7, 0};
    uint8_t i;

    memset(&st, 0, sizeof(st));
    st.meter_word = words[0];
    memcpy(st.station_ip, ip, sizeof(ip));
    memcpy(st.meter, f, sizeof(f));
    st.relay = 1;
    st.auto_off = 1;
    st.countdown_ctl = 2;
    st.usb1 = 1;
    st.follow = 0;
    st.bed_raw = 0x33;
    st.nozzle_raw = 0x65;
    st.duration_s = 60;
    st.left_s = 42;
    CHECK(pwr_touch_encode_status(&st, out, sizeof(out)) == 67);
    CHECK(out[0] == 0xAA && out[1] == 0x01 && out[2] == 0x3C);
    CHECK(out[3] == bytes[0]);
    CHECK(memcmp(out + 4, ip, 16) == 0);
    CHECK(out[20] == 0 && out[21] == 0 && out[22] == 0);
    expect_f32(out + 23, f[0]);
    expect_f32(out + 27, f[1]);
    expect_f32(out + 31, f[2]);
    expect_f32(out + 35, f[3]);
    expect_f32(out + 39, f[4]);
    CHECK(out[43] == 1 && out[44] == 1 && out[45] == 2 && out[46] == 1 && out[47] == 0);
    CHECK(out[48] == 0 && out[49] == 0 && out[50] == 0);
    CHECK(out[51] == 0x33 && out[52] == 0x65 && out[53] == 0 && out[54] == 0);
    CHECK(out[55] == 60 && out[56] == 0 && out[57] == 0 && out[58] == 0);
    CHECK(out[59] == 42 && out[60] == 0 && out[61] == 0 && out[62] == 0);
    /* The CRC covers cmd, n, and all 60 bytes. The literal CRC is a reflected CRC-16 (polynomial 0xA001, initial value
     * 0xFFFF) over frame bytes 1 to 62, computed outside this suite; the tail follows the CRC. */
    CHECK(out[63] == 0xBF);
    CHECK(out[64] == 0x2C);
    CHECK(out[65] == 0x5A && out[66] == 0xA5);
    /* Every meter word maps through the stock bit formula; unrelated low bits do not leak. */
    for (i = 0; i < 5; i++) {
        st.meter_word = words[i];
        CHECK(pwr_touch_encode_status(&st, out, sizeof(out)) == 67 && out[3] == bytes[i]);
    }
    st.meter_word = 0x1234; /* ((m >> 8) & 6) = 2, ((m >> 7) & 1) = 0. */
    CHECK(pwr_touch_encode_status(&st, out, sizeof(out)) == 67 && out[3] == 2);
    /* A nonfinite meter value keeps its exact bit pattern: the encoder never normalizes a float to a finite value. */
    st.meter[0] = INFINITY;
    CHECK(pwr_touch_encode_status(&st, out, sizeof(out)) == 67);
    CHECK(out[23] == 0x00 && out[24] == 0x00 && out[25] == 0x80 && out[26] == 0x7F);
    CHECK(pwr_touch_encode_status(&st, out, 66) == 0);
    CHECK(pwr_touch_encode_status(NULL, out, sizeof(out)) == 0);
}

/* ---------------------------------------------------------------- record codec */

/* Contract: the stored blob is version 2 plus the 109-byte record. A legacy 8-byte version 1 blob decodes with its
 * MAC and channel, zero credentials, and a legacy flag. A malformed blob is refused without erasure.
 * Defect it catches: a migration that rejects the old record, a wrong version, a wrong field offset, or a multicast
 * or channel-0 record.
 * Why no stronger test: the stored layout is a pure byte contract; the host can present every version and field. */
static void test_record_codec(void)
{
    /* Literal version 2 blob: version byte 0, the MAC at 1, the SSID at 7, the password at 40, the opaque u32 at 105,
     * and the channel at 109. Every other byte is zero. */
    static const uint8_t v2[110] = {
        [0] = 2,   [1] = 0x02, [2] = 0x00, [3] = 0x00, [4] = 0x00, [5] = 0x00, [6] = 0x02,
        [7] = 'h', [8] = 'o',  [9] = 'm',  [10] = 'e',
        [40] = 's', [41] = 'e', [42] = 'c', [43] = 'r', [44] = 'e', [45] = 't',
        [105] = 0x11, [106] = 0x22, [107] = 0x33, [108] = 0x44, [109] = 6,
    };
    uint8_t blob[110];
    uint8_t bad[110];
    uint8_t v1[8] = {1, 6, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02};
    uint8_t body[103];
    pwr_touch_record_t rec;
    pwr_touch_record_t out;
    bool legacy = false;

    memset(&rec, 0, sizeof(rec));
    memcpy(rec.addr, TOUCH, 6);
    memcpy(rec.ssid, "home", 5);
    memcpy(rec.password, "secret", 7);
    rec.opaque[0] = 0x11;
    rec.opaque[1] = 0x22;
    rec.opaque[2] = 0x33;
    rec.opaque[3] = 0x44;
    rec.channel = 6;
    pwr_touch_record_encode(&rec, blob);
    CHECK(memcmp(blob, v2, sizeof(v2)) == 0); /* The whole encoded blob against the literal, byte for byte. */
    CHECK(pwr_touch_record_decode(v2, sizeof(v2), &out, &legacy) && !legacy);
    CHECK(memcmp(&out, &rec, sizeof(out)) == 0); /* Every decoded field equals the encoded input. */
    CHECK(memcmp(out.addr, TOUCH, 6) == 0 && memcmp(out.ssid, "home", 5) == 0 && memcmp(out.password, "secret", 7) == 0 &&
          out.opaque[3] == 0x44 && out.channel == 6);
    CHECK(pwr_touch_record_decode(v1, sizeof(v1), &out, &legacy) && legacy && out.channel == 6 &&
          memcmp(out.addr, TOUCH, 6) == 0 && out.ssid[0] == 0 && out.opaque[0] == 0);
    /* Malformed forms, each one mutation of the literal blob. */
    CHECK(!pwr_touch_record_decode(v1, sizeof(v1) - 1, &out, &legacy));
    memcpy(bad, v2, sizeof(bad));
    bad[109] = 0; /* Channel 0: the boot decoder would never restore it. */
    CHECK(!pwr_touch_record_decode(bad, sizeof(bad), &out, &legacy));
    memcpy(bad, v2, sizeof(bad));
    bad[1] = 0x03; /* Multicast bit set. */
    CHECK(!pwr_touch_record_decode(bad, sizeof(bad), &out, &legacy));
    memcpy(bad, v2, sizeof(bad));
    memset(bad + 7, 'a', 33); /* Unterminated SSID. */
    CHECK(!pwr_touch_record_decode(bad, sizeof(bad), &out, &legacy));
    /* Body form: byte 102 is the record channel. */
    record_body(body, "ssid", "pass", 11);
    pwr_touch_record_from_body(&rec, TOUCH, body);
    CHECK(memcmp(rec.addr, TOUCH, 6) == 0 && rec.channel == 11 && memcmp(rec.ssid, "ssid", 4) == 0);
}

/* ---------------------------------------------------------------- adapter (real pwr_touch.c) */

/** Seeds a legacy version 1 record so the adapter boot path restores state 5. */
static void seed_v1(void)
{
    static const uint8_t v1[8] = {1, 6, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02};

    fake_nvs_seed(v1, sizeof(v1));
    memcpy(fake_settings_ssid, "home", 5);
    memcpy(fake_settings_pass, "secret", 7);
}

static void step_at(int64_t t, pwr_touch_owner_fx_t *fx)
{
    fake_now_us = t;
    pwr_touch_step(t, fx);
}

/**
 * Returns the adapter and every driver stub to their state at boot, so each adapter test starts cold and no test
 * depends on an earlier one. pwr_touch.c keeps all of its state in file-scope statics and pwr_touch_start() runs once
 * per process, so the test includes the product file and clears those statics here. The stub globals are cleared too:
 * the NVS store, the network status, the settings copy, the sent and added counters, and the last frame.
 */
static void adapter_reset(void)
{
    memset(&s_logic, 0, sizeof(s_logic));
    memset(&s_in, 0, sizeof(s_in));
    memset(&s_fx, 0, sizeof(s_fx));
    s_started = false;
    s_logic_ready = false;
    s_commands_ready = false;
    s_tx_hold = false;
    s_start_failed = false;
    s_now_ready = false;
    s_bcast_installed = false;
    s_peer_installed = false;
    memset(s_peer_installed_addr, 0, sizeof(s_peer_installed_addr));
    s_driver_gen_seen = 0;
    s_now_restart_failing = false;
    memset(&s_net, 0, sizeof(s_net));
    s_have_net = false;
    atomic_store(&s_cb_gen, 0u);
    s_tx_fail = 0;
    s_tx_dropped = 0;
    s_tx_retries = 0;
    memset(s_diag_serial_us, 0, sizeof(s_diag_serial_us));
    memset(s_diag_event_us, 0, sizeof(s_diag_event_us));
    atomic_store(&s_cb_total, 0u);
    s_bind_cb_base = 0;
    s_bind_counting = false;
    s_bind_count_log_us = 0;
    memset(s_txq, 0, sizeof(s_txq));
    s_txq_head = 0;
    s_txq_count = 0;
    memset(s_inflight, 0, sizeof(s_inflight));
    s_inflight_len = 0;
    s_inflight_retryable = false;
    s_inflight_is_retry = false;
    atomic_store(&s_tx_busy, false);
    atomic_store(&s_send_status, -1);
    pwr_touch_retry_init(&s_retry);
    memset(s_retry_frame, 0, sizeof(s_retry_frame));
    s_retry_len = 0;
    memset(s_statusq, 0, sizeof(s_statusq));
    s_status_head = 0;
    s_status_count = 0;
    s_drain_next_us = 0;
    memset(&s_stage, 0, sizeof(s_stage));
    s_persist_record = false;
    s_persist_cancel = false;

    fake_espnow_send_err = ESP_OK;
    fake_espnow_sent = 0;
    fake_espnow_deleted = 0;
    fake_espnow_added = 0;
    fake_espnow_deinits = 0;
    fake_espnow_add_err = ESP_OK;
    memset(&fake_espnow_peer_last, 0, sizeof(fake_espnow_peer_last));
    fake_espnow_calls = 0;
    fake_espnow_status_calls = 0;
    fake_now_us = 0;
    fake_nvs_erased = 0;
    fake_nvs_fail = 0;
    fake_nvs_written = 0;
    fake_nvs_len = 0;
    memset(fake_nvs_blob, 0, sizeof(fake_nvs_blob));
    fake_net_requests = 0;
    fake_net_bind_requests = 0;
    memset(fake_espnow_last, 0, sizeof(fake_espnow_last));
    fake_espnow_last_len = 0;
    memset(&fake_net_status, 0, sizeof(fake_net_status));
    memset(fake_settings_ssid, 0, sizeof(fake_settings_ssid));
    memset(fake_settings_pass, 0, sizeof(fake_settings_pass));
    fake_nvs_clear();
}

/** Fills the network stub with an ascending legal channel list, so the link can bind. */
static void stub_legal_channels(uint8_t first, uint8_t count)
{
    uint8_t i;

    fake_net_status.legal_count = count;
    for (i = 0; i < count; i++) {
        fake_net_status.legal[i] = (uint8_t)(first + i);
    }
}

/* A delayed network result cannot stage the old peer after a local or remote erase. */
static void test_adapter_unbind_discards_record(void)
{
    pwr_touch_rx_t rx;
    pwr_touch_owner_fx_t fx;
    pwr_touch_snapshot_t s;
    uint8_t body[103];

    for (int remote = 0; remote <= 1; remote++) {
        for (int accepted = 0; accepted <= 1; accepted++) {
            adapter_reset();
            seed_v1();
            CHECK(pwr_touch_start() == ESP_OK);
            record_body(body, "new", "pw", 11);
            rx_record(&rx, TOUCH, 3, 5, -40, body);
            pwr_touch_handle_rx(&rx, 1000, &fx);
            CHECK(fx.has_action && fx.action.kind == PWR_TOUCH_ACT_RECORD);
            if (remote) {
                rx_base(&rx, TOUCH, OWN, 6, -40, 4, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH,
                        (const uint8_t[]){0x5A, 0xA5}, 2, 0);
                pwr_touch_handle_rx(&rx, 1001, &fx);
            } else {
                CHECK(pwr_touch_unbind(1001, &fx) == PWR_TOUCH_CMD_ERASE_PENDING);
            }
            CHECK(fx.persist_erase && !fx.persist_record);
            pwr_touch_record_persisted(true, 1002, &fx);
            memset(&fx, 0, sizeof(fx));
            pwr_touch_record_applied(accepted, 1003, &fx);
            CHECK(!fx.persist_record && !fx.persist_cancel && pwr_touch_record_blob() == NULL);
            pwr_touch_snapshot(&s, 1004);
            CHECK(s.persist_ok && !s.have_peer && s.state == PWR_TOUCH_DISABLED);
        }
    }
}

/* Only the adapter captures the pending raw record. OTA must preserve it and allow an immediate retry. */
static void test_adapter_record_ota(void)
{
    pwr_touch_rx_t rx;
    pwr_touch_owner_fx_t fx;
    pwr_touch_snapshot_t snap;
    uint8_t body[103];

    adapter_reset();
    seed_v1();
    CHECK(pwr_touch_start() == ESP_OK);
    record_body(body, "first", "pw", 6);
    rx_record(&rx, TOUCH, 3, 5, -40, body);
    pwr_touch_handle_rx(&rx, 1000, &fx);
    CHECK(fx.has_action && fx.action.kind == PWR_TOUCH_ACT_RECORD);
    pwr_touch_tx_hold(true);
    record_body(body, "second", "pw", 11);
    rx_record(&rx, TOUCH, 3, 5, -40, body);
    rx.arrival_us = 1000000;
    pwr_touch_handle_rx(&rx, 1000000, &fx);
    CHECK(!fx.has_action && !fx.persist_record);
    pwr_touch_snapshot(&snap, 1000000);
    CHECK(snap.have_rx && snap.last_rx_age_ds == 0 && snap.state == PWR_TOUCH_LINKED);
    pwr_touch_tx_hold(false);
    pwr_touch_record_applied(true, 1000001, &fx);
    CHECK(fx.persist_record && pwr_touch_record_blob() && memcmp(pwr_touch_record_blob() + 7, "first", 6) == 0);
    pwr_touch_handle_rx(&rx, 1000002, &fx);
    CHECK(fx.has_action && fx.action.kind == PWR_TOUCH_ACT_RECORD);

    adapter_reset();
    CHECK(pwr_touch_start() == ESP_OK);
    CHECK(pwr_touch_bind_start(1000, &fx) == PWR_TOUCH_CMD_OK);
    rx_connect(&rx, TOUCH);
    pwr_touch_handle_rx(&rx, 1001, &fx);
    pwr_touch_tx_hold(true);
    rx_record(&rx, TOUCH, 4, 4, -40, body);
    pwr_touch_handle_rx(&rx, 1002, &fx);
    CHECK(!fx.has_action && !fx.persist_record);
    pwr_touch_tx_hold(false);
    pwr_touch_handle_rx(&rx, 1003, &fx);
    CHECK(fx.has_action && fx.action.kind == PWR_TOUCH_ACT_RECORD);
    pwr_touch_record_applied(true, 1004, &fx);
    pwr_touch_snapshot(&snap, 1004);
    CHECK(snap.state == PWR_TOUCH_LINKED && snap.channel == 11);
}

/* A new candidate supersedes a captured record even if the first network result arrives during hello. */
static void test_adapter_replacement_discards_record(void)
{
    pwr_touch_rx_t rx;
    pwr_touch_owner_fx_t fx;
    uint8_t body[103];

    adapter_reset();
    seed_v1();
    CHECK(pwr_touch_start() == ESP_OK);
    record_body(body, "updated", "pw", 11);
    rx_record(&rx, TOUCH, 3, 5, -40, body);
    pwr_touch_handle_rx(&rx, 1000, &fx);
    CHECK(fx.has_action && fx.action.kind == PWR_TOUCH_ACT_RECORD);
    CHECK(pwr_touch_bind_start(1001, &fx) == PWR_TOUCH_CMD_OK);
    rx_connect(&rx, TOUCH2);
    pwr_touch_handle_rx(&rx, 1002, &fx);
    CHECK(fake_espnow_peer_last.encrypt && memcmp(fake_espnow_peer_last.peer_addr, TOUCH2, 6) == 0);
    pwr_touch_record_applied(true, 1003, &fx);
    CHECK(!fx.persist_record && !fx.persist_cancel && pwr_touch_record_blob() == NULL);
}

/* The adapter must not report durable removal while the owner still has a failed erase to retry. */
static void test_adapter_unbind_retry(void)
{
    pwr_touch_owner_fx_t fx;
    pwr_touch_snapshot_t s;

    adapter_reset();
    CHECK(pwr_touch_start() == ESP_OK);
    CHECK(pwr_touch_unbind(1000, &fx) == PWR_TOUCH_CMD_OK && !fx.persist_erase);
    adapter_reset();
    seed_v1();
    CHECK(pwr_touch_start() == ESP_OK);
    CHECK(pwr_touch_unbind(1000, &fx) == PWR_TOUCH_CMD_ERASE_PENDING && fx.persist_erase);
    pwr_touch_record_persisted(false, 1001, &fx);
    CHECK(pwr_touch_unbind(1002, &fx) == PWR_TOUCH_CMD_ERASE_PENDING && !fx.persist_erase);
    pwr_touch_snapshot(&s, 1003);
    CHECK(!s.persist_ok && s.error == PWR_TOUCH_ERR_ERASE && !s.have_peer);
    pwr_touch_record_persisted(true, 5001001, &fx);
    CHECK(pwr_touch_unbind(5001002, &fx) == PWR_TOUCH_CMD_OK && !fx.persist_erase);
    pwr_touch_snapshot(&s, 5001003);
    CHECK(s.persist_ok && !s.have_peer && s.state == PWR_TOUCH_DISABLED);
}

/* Contract: when the network manager reports a Wi-Fi driver restart, the adapter starts ESP-NOW again once and installs
 * exactly the peers it had (the broadcast peer and the encrypted Touch peer), because the driver stop removed their
 * keys; an unchanged restart count installs nothing; a failed reinstall keeps the wanted peers and repeats on the next
 * step until it succeeds.
 * Defect it catches: a link that stays lost after the restart (observed 2026-12 on the owner's PWR before this fix), a
 * Touch peer installed again without encryption or with another address, a reinstall on every pass, a dropped
 * broadcast peer, or one failed reinstall that marks the restart as handled and leaves the link down until reboot. Why no stronger test: the adapter is the real product file; only the device shows the keys. */
static void test_adapter_reinstalls_peers_after_driver_restart(void)
{
    pwr_touch_owner_fx_t fx;

    adapter_reset();
    seed_v1();
    fake_now_us = 1000;
    CHECK(pwr_touch_start() == ESP_OK);
    CHECK(fake_espnow_added == 2 && fake_espnow_deinits == 0);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    fake_net_status.driver_generation = 1; /* The manager restarted the driver. */
    fake_espnow_add_err = ESP_FAIL;        /* The first reinstall fails. */
    memset(&fx, 0, sizeof(fx));
    step_at(2000, &fx);
    CHECK(fake_espnow_deinits == 1 && fake_espnow_added == 2);
    fake_espnow_add_err = ESP_OK;
    memset(&fx, 0, sizeof(fx));
    step_at(2500, &fx); /* The next step tries again. */
    CHECK(fake_espnow_deinits == 2);
    CHECK(fake_espnow_added == 4); /* Broadcast and the Touch peer again, nothing else. */
    CHECK(memcmp(fake_espnow_peer_last.peer_addr, TOUCH, 6) == 0 && fake_espnow_peer_last.encrypt);
    memset(&fx, 0, sizeof(fx));
    step_at(3000, &fx);
    CHECK(fake_espnow_deinits == 2 && fake_espnow_added == 4); /* Same count: no further reinstall. */
}

/* Contract: the adapter installs the broadcast peer also without a stored peer, restores state 5 from a legacy
 * record without a hello, sends the first keepalive at once, captures immutable status frames, drains one per
 * 200 ms, holds ten frames, makes one status attempt plus three retries 5 s apart, then clears alive without
 * blocking, and recovers on admitted traffic.
 * Defect it catches: a boot hello, a status frame that changes after dispatch, a burst drain, an 11th queued reply,
 * a retry that loses order or blocks, or a lost flag that no message can clear.
 * Why no stronger test: the real adapter runs against driver stubs; the owner loop timing is exactly controlled. */
static void test_adapter_queue_and_retry(void)
{
    pwr_touch_owner_fx_t fx;
    pwr_touch_status_t st;
    pwr_touch_snapshot_t s;
    pwr_touch_rx_t rx;
    int sent;
    int i;

    adapter_reset();
    CHECK(!pwr_touch_commands_ready());
    seed_v1();
    fake_now_us = 1000;
    CHECK(pwr_touch_start() == ESP_OK);
    CHECK(pwr_touch_commands_ready() && pwr_touch_running());
    CHECK(fake_espnow_added == 2); /* Broadcast and the restored encrypted peer, and nothing else. */
    CHECK(fake_espnow_sent == 1);  /* The first keepalive with a restored peer. */
    CHECK(fake_espnow_last_len == 12 && fake_espnow_last[0] == 8 && fake_espnow_last[1] == 5 &&
          fake_espnow_last[4] == 6 && memcmp(fake_espnow_last + 5, TOUCH, 6) == 0);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    s = (pwr_touch_snapshot_t){0};
    pwr_touch_snapshot(&s, 1000);
    CHECK(s.state == PWR_TOUCH_LINKED && s.reachable && s.have_peer);

    memset(&st, 0, sizeof(st));
    memcpy(st.station_ip, "10.0.0.5", 8);
    st.left_s = 11;
    st.meter[0] = 230.5f;
    CHECK(pwr_touch_queue_status(&st, 1000) == 0);
    sent = fake_espnow_sent;
    memset(&fx, 0, sizeof(fx));
    step_at(1000, &fx);
    CHECK(fake_espnow_sent == sent + 1);
    CHECK(fake_espnow_last_len == 79 && fake_espnow_last[0] == 5 && fake_espnow_last[1] == 5 &&
          fake_espnow_last[11] == 67 && fake_espnow_last[12] == 0xAA && fake_espnow_last[13] == 0x01);
    CHECK(fake_espnow_last[16] == '1');     /* Status byte 1 is the live IP text. */
    CHECK(fake_espnow_last[15 + 56] == 11); /* Status byte 56 is the low byte of time left. */
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    /* The frame is immutable after dispatch: a later source change cannot alter it. */
    st.left_s = 33;
    CHECK(pwr_touch_queue_status(&st, 1000) == 0);
    st.left_s = 44;
    memset(&fx, 0, sizeof(fx));
    step_at(1000 + 100000, &fx);
    CHECK(fake_espnow_sent == sent + 1); /* Not due before the 200 ms service tick. */
    step_at(1000 + 200000, &fx);
    CHECK(fake_espnow_sent == sent + 2 && fake_espnow_last[15 + 56] == 33);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    /* Ten slots, then a refusal. */
    for (i = 0; i < 10; i++) {
        st.left_s = (uint32_t)(100 + i);
        CHECK(pwr_touch_queue_status(&st, 1000 + 200000) == 0);
    }
    st.left_s = 999;
    CHECK(pwr_touch_queue_status(&st, 1000 + 200000) == -1);
    /* Drain the ten captured frames, then leave exactly one for the retry chain below. */
    {
        int64_t t = 1000 + 2 * 200000;
        int k;

        for (k = 0; k < 10; k++) {
            int before = fake_espnow_sent;

            step_at(t, &fx);
            CHECK(fake_espnow_sent == before + 1);
            /* The k-th captured reply leaves here, so a reordered drain or a changed frame body fails. */
            CHECK(fake_espnow_last[15 + 56] == (uint8_t)(100 + k));
            fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
            t += 200000;
        }
    }
    st.left_s = 77;
    CHECK(pwr_touch_queue_status(&st, 2400000) == 0);
    /* A synchronous send failure starts the 5 s retry chain: one attempt plus three retries, each exactly 5 s after
     * the failure that scheduled it, then alive clears. Admitted keepalives keep receive supervision fresh, so only
     * the exhausted retry chain can clear alive here. */
    fake_espnow_send_err = ESP_ERR_INVALID_STATE;
    fake_espnow_status_calls = 0;
    memset(&fx, 0, sizeof(fx));
    step_at(2401000, &fx); /* Attempt 1 fails at once. */
    CHECK(fake_espnow_status_calls == 1);
    step_at(2401001, &fx); /* Consume the failure: retry 1 is due at 7401001. */
    rx_base(&rx, TOUCH, OWN, 6, -40, 8, 5, PWR_TOUCH_CLASS_TOUCH, PWR_TOUCH_FLAGS_TOUCH, NULL, 0, 0);
    fake_now_us = 2401001;
    pwr_touch_handle_rx(&rx, 2401001, &fx); /* A keepalive keeps the receive age short during the chain. */
    step_at(7401000, &fx);
    CHECK(fake_espnow_status_calls == 1); /* One microsecond before the boundary: no retry yet. */
    step_at(7401001, &fx);
    CHECK(fake_espnow_status_calls == 2); /* Retry 1 at exactly 5 s. */
    step_at(7401002, &fx); /* Consume it: retry 2 is due at 12401002. */
    fake_now_us = 7401002;
    pwr_touch_handle_rx(&rx, 7401002, &fx);
    step_at(12401001, &fx);
    CHECK(fake_espnow_status_calls == 2);
    step_at(12401002, &fx);
    CHECK(fake_espnow_status_calls == 3); /* Retry 2 at exactly 5 s. */
    step_at(12401003, &fx); /* Consume it: retry 3 is due at 17401003. */
    fake_now_us = 12401003;
    pwr_touch_handle_rx(&rx, 12401003, &fx);
    step_at(17401002, &fx);
    CHECK(fake_espnow_status_calls == 3);
    step_at(17401003, &fx);
    CHECK(fake_espnow_status_calls == 4); /* The last retry. */
    step_at(17401004, &fx); /* Its failure exhausts the chain and clears alive. */
    CHECK(fx.publish);
    s = (pwr_touch_snapshot_t){0};
    pwr_touch_snapshot(&s, 17401004);
    CHECK(s.state == PWR_TOUCH_LOST && !s.reachable && s.error == PWR_TOUCH_ERR_LOST);
    CHECK(pwr_touch_queue_status(&st, 17401004) == -1); /* The gate is closed while alive is false. */
    /* Any admitted traffic restores alive and a new status reply drains again. */
    rx.arrival_us = 17401005;
    memset(&fx, 0, sizeof(fx));
    fake_espnow_send_err = ESP_OK;
    fake_now_us = 17401005;
    pwr_touch_handle_rx(&rx, 17401005, &fx);
    CHECK(fx.publish);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS); /* The recovery keepalive, if one was due. */
    st.left_s = 88;
    CHECK(pwr_touch_queue_status(&st, 17401005) == 0);
    sent = fake_espnow_sent;
    step_at(17401005 + 200000, &fx);
    CHECK(fake_espnow_sent == sent + 1);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    s = (pwr_touch_snapshot_t){0};
    pwr_touch_snapshot(&s, 17401005 + 200000);
    CHECK(s.reachable);
}

/* Contract: a bind drops the retry chain of the old link, so a status reply whose send failed before the bind is not
 * retried through the new link when its retry falls due.
 * Defect it catches: a bind that clears the status queue but keeps the pending retry, which sends a reply of the old
 * link to the new peer.
 * Why no stronger test: test_adapter_bind_record_and_http seeds only an unsent reply; no other case binds with a retry
 * pending. */
static void test_adapter_bind_drops_retry(void)
{
    pwr_touch_owner_fx_t fx;  /* Owner effects of one step. */
    pwr_touch_status_t st;    /* Status reply of the old link. */
    int64_t base = 1000000;   /* Start of the scenario. */

    adapter_reset();
    stub_legal_channels(1, 11);
    seed_v1();
    fake_now_us = base;
    CHECK(pwr_touch_start() == ESP_OK);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS); /* The boot keepalive of the restored peer. */
    memset(&st, 0, sizeof(st));
    st.left_s = 55;
    CHECK(pwr_touch_queue_status(&st, base) == 0);
    fake_espnow_send_err = ESP_ERR_INVALID_STATE;
    fake_espnow_status_calls = 0;
    memset(&fx, 0, sizeof(fx));
    step_at(base + 1, &fx);                       /* The status send fails at once. */
    CHECK(fake_espnow_status_calls == 1);
    step_at(base + 2, &fx);                       /* Consume the failure: the retry is due at base + 5000002. */
    fake_espnow_send_err = ESP_OK;
    memset(&fx, 0, sizeof(fx));
    CHECK(pwr_touch_bind_start(base + 3, &fx) == PWR_TOUCH_CMD_OK);
    step_at(base + 5000002, &fx);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    step_at(base + 5200002, &fx);
    CHECK(fake_espnow_status_calls == 1);         /* The old retry never left. */
}

/* Contract: binding clears the status queue (test_adapter_bind_drops_retry covers the retry chain), the bind sweep requests country channels through the
 * network owner, an empty 00/01 from the Touch enters state 4, the 04/04 record produces an owner action, and only
 * pwr_touch_record_applied(true) sends S3. The changed record is written as version 2 before the driver result, so
 * a failed application still persists it, and an identical record is not written again. The HTTP path applies the
 * shared mapping with a caller-supplied modulo-256 logical length (the JSON conversion is in pwr_control.c and is not
 * reached here), and reports cmd 1 and cmd 5 with an actual length other than 7 as failures.
 * Defect it catches: a bind that keeps stale replies, a record reply before acceptance, a version 1 write, a
 * driver failure that discards the changed record, a flash write for every unchanged refresh, a wrong HTTP logical
 * length, or an HTTP cmd 1 success.
 * Why no stronger test: the adapter is the real product file; the driver stubs expose every send and NVS write. */
static void test_adapter_bind_record_and_http(void)
{
    pwr_touch_owner_fx_t fx;
    pwr_touch_snapshot_t s;
    pwr_touch_status_t st;
    pwr_touch_rx_t rx;
    uint8_t rec[103];
    uint8_t http[512];
    uint8_t f[280];
    size_t fn;
    int sent;
    int64_t base = 1000000;

    adapter_reset();
    stub_legal_channels(1, 11);
    seed_v1(); /* A restored link can capture one status reply before the new bind. */
    fake_now_us = base;
    CHECK(pwr_touch_start() == ESP_OK);
    memset(&st, 0, sizeof(st));
    st.left_s = 55;
    CHECK(pwr_touch_queue_status(&st, base) == 0); /* One unsent reply of the old link. */
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);    /* The boot keepalive of the restored peer. */
    memset(&fx, 0, sizeof(fx));
    CHECK(pwr_touch_bind_start(base, &fx) == PWR_TOUCH_CMD_OK);
    s = (pwr_touch_snapshot_t){0};
    pwr_touch_snapshot(&s, base);
    CHECK(s.state == PWR_TOUCH_BINDING);
    CHECK(fake_net_bind_requests == 1); /* One bind hop request for channel 1. */
    /* The network owner acknowledges channel 1, so the advertisement goes out. */
    fake_net_status.generation = 1;
    fake_net_status.ready = true;
    fake_net_status.error = PD_NETPOL_ERR_NONE;
    fake_net_status.channel = 1;
    memset(&fx, 0, sizeof(fx));
    step_at(base + 100, &fx);
    CHECK(fake_espnow_last[0] == 1 && fake_espnow_last[1] == 1 && fake_espnow_last[4] == 0x0F);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    memset(&fx, 0, sizeof(fx));
    step_at(base + 101, &fx); /* Consume the advertisement completion before the next send. */
    /* Inject the empty connect from the Touch. */
    rx_connect(&rx, TOUCH);
    memset(&fx, 0, sizeof(fx));
    fake_now_us = base + 200;
    pwr_touch_handle_rx(&rx, base + 200, &fx);
    s = (pwr_touch_snapshot_t){0};
    pwr_touch_snapshot(&s, base + 200);
    CHECK(s.state == PWR_TOUCH_HELLO);
    CHECK(fake_espnow_last_len == 12 && fake_espnow_last[0] == 4 && fake_espnow_last[1] == 4);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    memset(&fx, 0, sizeof(fx));
    step_at(base + 201, &fx); /* Consume the hello completion before the record reply. */
    /* The record produces an action but no link reply yet. */
    record_body(rec, "home", "secret", 6);
    rx_record(&rx, TOUCH, 4, 4, -40, rec);
    sent = fake_espnow_sent;
    memset(&fx, 0, sizeof(fx));
    fake_now_us = base + 400;
    pwr_touch_handle_rx(&rx, base + 400, &fx);
    CHECK(fx.has_action && fx.action.kind == PWR_TOUCH_ACT_RECORD);
    CHECK(fake_espnow_sent == sent); /* No S3 before the driver result. */
    /* Acceptance sends S3 and requests the version 2 write. */
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_applied(true, base + 401, &fx);
    CHECK(fake_espnow_sent == sent + 1 && fake_espnow_last[0] == 5 && fake_espnow_last[1] == 5 &&
          fake_espnow_last[11] == 0);
    CHECK(fx.persist_record); /* The owner must write the record through its scheduler. */
    {
        const uint8_t *blob = pwr_touch_record_blob();

        CHECK(blob != NULL && blob[0] == 2);
        CHECK(blob != NULL && memcmp(blob + 1, TOUCH, 6) == 0 && memcmp(blob + 7, "home", 4) == 0 &&
              memcmp(blob + 40, "secret", 6) == 0 && blob[109] == 6);
    }
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_persisted(true, base + 402, &fx); /* The owner write succeeded. */
    CHECK(pwr_touch_record_blob() == NULL && fx.publish);
    /* The bind dropped the captured reply: it must not drain through the new link, even when its tick is due. The
     * fresh link's first keepalive takes the send slot at the first tick, and the drain cadence moves on, so the reply
     * would leave on the second tick. */
    memset(&fx, 0, sizeof(fx));
    step_at(base + 250000, &fx);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    step_at(base + 450000, &fx);
    CHECK(fake_espnow_status_calls == 0);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS); /* The keepalive of the new link. */
    /* A changed 03/05 record is requested even when the driver application fails: stock copies and marks it dirty
     * first, and only link completion and S3 wait for the result. */
    record_body(rec, "lab", "pw", 11);
    rx_record(&rx, TOUCH, 3, 5, -40, rec);
    memset(&fx, 0, sizeof(fx));
    fake_now_us = base + 600000;
    pwr_touch_handle_rx(&rx, base + 600000, &fx);
    CHECK(fx.has_action && fx.action.kind == PWR_TOUCH_ACT_RECORD && pwr_touch_record_blob() == NULL);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_applied(false, base + 600001, &fx);
    CHECK(fx.persist_record); /* The request reaches the owner before any driver result. */
    CHECK(pwr_touch_record_blob() != NULL && pwr_touch_record_blob()[0] == 2 &&
          memcmp(pwr_touch_record_blob() + 7, "lab", 3) == 0 && pwr_touch_record_blob()[109] == 11);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_persisted(true, base + 600002, &fx);
    CHECK(pwr_touch_record_blob() == NULL);
    /* The same 03/05 record again (past the 500 ms record gate) is not requested again: the stock compares the
     * 109 bytes before it marks the record dirty. */
    memset(&fx, 0, sizeof(fx));
    fake_now_us = base + 1200000;
    pwr_touch_handle_rx(&rx, base + 1200000, &fx);
    CHECK(fx.has_action && fx.action.kind == PWR_TOUCH_ACT_RECORD);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_applied(true, base + 1200001, &fx);
    CHECK(!fx.persist_record && pwr_touch_record_blob() == NULL);

    /* HTTP mapping: cmd 2 selector 2 value 2 keeps pause 2. */
    fn = aa_build(f, 2, (const uint8_t[]){2, 2}, 2, 0);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_handle_http_frame(f, fn, (uint8_t)fn, 0, base + 10000, base + 10000, &fx);
    CHECK(fx.handler_result_valid && fx.handler_result == 0 && fx.has_action &&
          fx.action.kind == PWR_TOUCH_ACT_CD_CONTROL && fx.action.value == 2);
    /* HTTP has no cmd 1. */
    fn = aa_build(f, 1, NULL, 0, 0);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_handle_http_frame(f, fn, (uint8_t)fn, 0, base + 10000, base + 10000, &fx);
    CHECK(fx.handler_result_valid && fx.handler_result == -1 && !fx.has_action);
    /* Cmd 5 with the actual length 7 succeeds; a padded actual length 8 fails. */
    fn = aa_build(f, 5, NULL, 0, 0);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_handle_http_frame(f, fn, (uint8_t)fn, 0, base + 10000, base + 10000, &fx);
    CHECK(fx.handler_result == 0 && fx.action.kind == PWR_TOUCH_ACT_ENERGY_RESET);
    fn = aa_build(f, 5, NULL, 0, 1);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_handle_http_frame(f, fn, (uint8_t)fn, 0, base + 10000, base + 10000, &fx);
    CHECK(fx.handler_result == -1 && fx.action.kind == PWR_TOUCH_ACT_NONE);
    /* A selector above 4: value 0 is a successful no-op, value 2 is a handler failure. */
    fn = aa_build(f, 2, (const uint8_t[]){9, 0}, 2, 0);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_handle_http_frame(f, fn, (uint8_t)fn, 0, base + 10000, base + 10000, &fx);
    CHECK(fx.handler_result == 0 && !fx.has_action);
    fn = aa_build(f, 2, (const uint8_t[]){9, 2}, 2, 0);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_handle_http_frame(f, fn, (uint8_t)fn, 0, base + 10000, base + 10000, &fx);
    CHECK(fx.handler_result == -1 && !fx.has_action);
    /* Modulo-256 logical length: a 9-byte frame followed by 256 bytes arrives as 265 backing bytes. */
    memset(http, 0, sizeof(http));
    fn = aa_build(http, 2, (const uint8_t[]){2, 1}, 2, 0);
    memset(http + fn, 0x77, 256);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_handle_http_frame(http, fn + 256, (uint8_t)fn, 0, base + 10000, base + 10000, &fx);
    CHECK(fx.handler_result == 0 && fx.action.kind == PWR_TOUCH_ACT_CD_CONTROL && fx.action.value == 1);
    /* Local unbind clears the association and requests the record erase from the owner scheduler. */
    memset(&fx, 0, sizeof(fx));
    CHECK(pwr_touch_unbind(base + 500000, &fx) == PWR_TOUCH_CMD_ERASE_PENDING);
    CHECK(fx.persist_erase); /* The owner must erase the stored record. */
    memset(&fx, 0, sizeof(fx));
    step_at(base + 500001, &fx);
    s = (pwr_touch_snapshot_t){0};
    pwr_touch_snapshot(&s, base + 500002);
    CHECK(s.state == PWR_TOUCH_DISABLED && !s.have_peer);
}

/** Fills the version 2 blob that one record body must produce: version, TOUCH, ssid, password, opaque, channel. */
static void expected_record_blob(uint8_t out[110], const char *ssid, const char *password, uint8_t channel)
{
    memset(out, 0, 110);
    out[0] = 2; /* Version 2. */
    memcpy(out + 1, TOUCH, 6);
    memcpy(out + 7, ssid, strlen(ssid));
    memcpy(out + 40, password, strlen(password));
    out[105] = 0x11;
    out[106] = 0x22;
    out[107] = 0x33;
    out[108] = 0x44;
    out[109] = channel;
}

/* Contract: the adapter requests no record write for a record that the boot decoder would reject. A channel-zero
 * record passes the link logic and the record handler, but the write request stays unset and no blob is exposed to
 * the owner, so the next boot can never find a record that it drops.
 * Defect it catches: the decode check placed after the write request, or no check at all, so the owner persists a
 * version 2 blob whose channel 0 the boot path can never restore.
 * Why no stronger test: test_record_codec covers the decoder alone, and test_adapter_bind_record_and_http covers the
 * stock write-before-result order for an accepted record; only this case places an admitted record that the decoder
 * rejects at the adapter's write-request boundary. */
static void test_record_save_requires_decodable_blob(void)
{
    pwr_touch_owner_fx_t fx;
    pwr_touch_rx_t rx;
    uint8_t rec[103];
    int64_t base = 1000000;

    adapter_reset();
    stub_legal_channels(1, 11);
    fake_now_us = base;
    CHECK(pwr_touch_start() == ESP_OK);
    memset(&fx, 0, sizeof(fx));
    CHECK(pwr_touch_bind_start(base, &fx) == PWR_TOUCH_CMD_OK);
    fake_net_status.generation = 1;
    fake_net_status.ready = true;
    fake_net_status.error = PD_NETPOL_ERR_NONE;
    fake_net_status.channel = 1;
    memset(&fx, 0, sizeof(fx));
    step_at(base + 100, &fx);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    memset(&fx, 0, sizeof(fx));
    step_at(base + 101, &fx);
    rx_connect(&rx, TOUCH);
    memset(&fx, 0, sizeof(fx));
    fake_now_us = base + 200;
    pwr_touch_handle_rx(&rx, base + 200, &fx);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    memset(&fx, 0, sizeof(fx));
    step_at(base + 201, &fx);

    /* Channel 0 passes the link logic but fails the boot decoder: nothing may be requested. */
    record_body(rec, "home", "secret", 0);
    rx_record(&rx, TOUCH, 4, 4, -40, rec);
    memset(&fx, 0, sizeof(fx));
    fake_now_us = base + 400;
    pwr_touch_handle_rx(&rx, base + 400, &fx);
    CHECK(fx.has_action && fx.action.kind == PWR_TOUCH_ACT_RECORD);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_applied(true, base + 401, &fx);
    CHECK(!fx.persist_record && !fx.persist_erase && pwr_touch_record_blob() == NULL);
}

/* Contract: an HTTP contact from the learned address keeps the Touch reachable with no peer and no ESP-NOW link, and
 * the presence ends 180 s later with one publish. Defect it catches: an HTTP presence that never expires without a new
 * request, so a powered-off Touch stays reachable. Why no stronger test: the real adapter runs against driver stubs,
 * and the owner step is the exact call that publishes. */
static void test_http_presence_expires_without_peer(void)
{
    pwr_touch_owner_fx_t fx;
    pwr_touch_snapshot_t s;
    uint8_t f[16];
    size_t fn;
    int64_t base = 1000000;

    adapter_reset();
    fake_now_us = base;
    CHECK(pwr_touch_start() == ESP_OK); /* No stored record: state 0 and no peer. */
    pwr_touch_snapshot(&s, base);
    CHECK(s.state == PWR_TOUCH_DISABLED && !s.have_peer);
    CHECK(!s.reachable && !s.have_http);
    fn = aa_build(f, 2, (const uint8_t[]){0, 0}, 2, 0);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_handle_http_frame(f, fn, (uint8_t)fn, 0x0100000A, base, base, &fx);
    CHECK(fx.handler_result_valid && fx.handler_result == 0);
    pwr_touch_snapshot(&s, base);
    CHECK(!s.have_http); /* The address is learned only after the owner accepts the action. */
    pwr_touch_action_done(true, &fx);
    pwr_touch_snapshot(&s, base);
    CHECK(s.reachable && s.have_http);
    memset(&fx, 0, sizeof(fx));
    step_at(base + 180000000 - 1, &fx);
    CHECK(!fx.publish);
    pwr_touch_snapshot(&s, base + 180000000 - 1);
    CHECK(s.reachable);
    memset(&fx, 0, sizeof(fx));
    step_at(base + 180000000, &fx); /* Exactly at the 180 s deadline the presence ends. */
    CHECK(fx.publish);
    pwr_touch_snapshot(&s, base + 180000000);
    CHECK(!s.reachable && s.have_http);
    memset(&fx, 0, sizeof(fx));
    step_at(base + 180000001, &fx); /* One more step must not publish again. */
    CHECK(!fx.publish);
}

/* Contract: an accepted record that equals the durable record cancels the pending write of a superseded record, so
 * the owner writes nothing older; a failed write keeps the durable record known and reports a persist error; a clean
 * identical re-bind reports the record as saved. Defect it catches: a pending B surviving an accepted A because A
 * equals the saved bytes, which later makes B durable; a failed write reported as a pending erase; or a clean re-bind
 * that leaves persist_ok false forever. Why no stronger test: the adapter is the real product file; the owner scheduler
 * and NVS are covered by the pwr_persist suite. */
static void test_record_cancel_superseded_write(void)
{
    pwr_touch_owner_fx_t fx;
    pwr_touch_rx_t rx;
    uint8_t a_rec[103];
    uint8_t b_rec[103];
    uint8_t a_blob[110];
    int64_t base = 1000000;

    adapter_reset();
    stub_legal_channels(1, 11);
    fake_now_us = base;
    CHECK(pwr_touch_start() == ESP_OK);
    memset(&fx, 0, sizeof(fx));
    CHECK(pwr_touch_bind_start(base, &fx) == PWR_TOUCH_CMD_OK);
    fake_net_status.generation = 1;
    fake_net_status.ready = true;
    fake_net_status.error = PD_NETPOL_ERR_NONE;
    fake_net_status.channel = 1;
    memset(&fx, 0, sizeof(fx));
    step_at(base + 100, &fx);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    memset(&fx, 0, sizeof(fx));
    step_at(base + 101, &fx);
    rx_connect(&rx, TOUCH);
    memset(&fx, 0, sizeof(fx));
    fake_now_us = base + 200;
    pwr_touch_handle_rx(&rx, base + 200, &fx);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    memset(&fx, 0, sizeof(fx));
    step_at(base + 201, &fx);

    /* A is requested and written by the owner. */
    record_body(a_rec, "alpha", "pw1", 3);
    rx_record(&rx, TOUCH, 4, 4, -40, a_rec);
    memset(&fx, 0, sizeof(fx));
    fake_now_us = base + 400;
    pwr_touch_handle_rx(&rx, base + 400, &fx);
    CHECK(fx.has_action && fx.action.kind == PWR_TOUCH_ACT_RECORD);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_applied(true, base + 401, &fx);
    CHECK(fx.persist_record && pwr_touch_record_blob() != NULL);
    expected_record_blob(a_blob, "alpha", "pw1", 3);
    CHECK(memcmp(pwr_touch_record_blob(), a_blob, 110) == 0);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_persisted(true, base + 402, &fx); /* The owner wrote A: it is durable. */
    CHECK(pwr_touch_record_blob() == NULL);
    /* The fresh link's reply and its first keepalive are in the send slot: complete and consume both, so the re-bind
     * below opens with an idle transport. */
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    memset(&fx, 0, sizeof(fx));
    step_at(base + 403, &fx);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    memset(&fx, 0, sizeof(fx));
    step_at(base + 404, &fx);

    /* B is accepted, then its write fails: the scheduler keeps it for the 5 s retry. */
    record_body(b_rec, "lab", "pw", 11);
    rx_record(&rx, TOUCH, 3, 5, -40, b_rec);
    memset(&fx, 0, sizeof(fx));
    fake_now_us = base + 700000;
    pwr_touch_handle_rx(&rx, base + 700000, &fx);
    CHECK(fx.has_action && fx.action.kind == PWR_TOUCH_ACT_RECORD);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_applied(true, base + 700001, &fx);
    CHECK(fx.persist_record && pwr_touch_record_blob() != NULL && pwr_touch_record_blob()[109] == 11);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_persisted(false, base + 700002, &fx); /* The owner write failed. */
    CHECK(pwr_touch_record_blob() != NULL && pwr_touch_record_blob()[109] == 11); /* B stays for its retry. */
    {
        pwr_touch_snapshot_t snap; /* The failed write keeps the durable A known: a persist error, not an erase. */

        pwr_touch_snapshot(&snap, base + 700003);
        CHECK(!snap.persist_ok && snap.error == PWR_TOUCH_ERR_PERSIST);
    }

    /* A is accepted again and equals the durable record: it cancels the pending B write. */
    rx_record(&rx, TOUCH, 3, 5, -40, a_rec);
    memset(&fx, 0, sizeof(fx));
    fake_now_us = base + 1400000;
    pwr_touch_handle_rx(&rx, base + 1400000, &fx);
    CHECK(fx.has_action && fx.action.kind == PWR_TOUCH_ACT_RECORD);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_applied(true, base + 1400001, &fx);
    CHECK(fx.persist_cancel && !fx.persist_record && pwr_touch_record_blob() == NULL);
    {
        pwr_touch_snapshot_t snap; /* The durable record is the accepted one: no operation remains. */

        pwr_touch_snapshot(&snap, base + 1400002);
        CHECK(snap.persist_ok && snap.error == PWR_TOUCH_ERR_NONE);
    }

    /* A clean re-bind with the same Touch and the durable A record: nothing is written and nothing stays pending. */
    base += 5000000; /* Past the 2 s record gate after the last A at base + 1.4 s. */
    memset(&fx, 0, sizeof(fx));
    CHECK(pwr_touch_bind_start(base, &fx) == PWR_TOUCH_CMD_OK);
    fake_net_status.generation++;
    memset(&fx, 0, sizeof(fx));
    step_at(base + 100, &fx);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    memset(&fx, 0, sizeof(fx));
    step_at(base + 101, &fx);
    rx_connect(&rx, TOUCH);
    memset(&fx, 0, sizeof(fx));
    fake_now_us = base + 200;
    pwr_touch_handle_rx(&rx, base + 200, &fx);
    fake_espnow_complete(ESP_NOW_SEND_SUCCESS);
    memset(&fx, 0, sizeof(fx));
    step_at(base + 201, &fx);
    rx_record(&rx, TOUCH, 4, 4, -40, a_rec);
    memset(&fx, 0, sizeof(fx));
    fake_now_us = base + 400;
    pwr_touch_handle_rx(&rx, base + 400, &fx);
    CHECK(fx.has_action && fx.action.kind == PWR_TOUCH_ACT_RECORD);
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_applied(true, base + 401, &fx);
    CHECK(!fx.persist_record && pwr_touch_record_blob() == NULL);
    {
        pwr_touch_snapshot_t snap; /* The identical durable record leaves nothing pending. */

        pwr_touch_snapshot(&snap, base + 402);
        CHECK(snap.state == PWR_TOUCH_LINKED && snap.persist_ok && snap.error == PWR_TOUCH_ERR_NONE);
    }
}

/* ---------------------------------------------------------------- main */

/* Contract: the status gates admit only a linked ready peer with life or station, and a queued frame with a free
 * radio; a bind start opens only from the advertisement state; the retry arms one 5 s attempt per failure up to
 * three and exhausts after; the record staging writes a changed record, cancels on a durable match, warns on an
 * undecodable one, and records the NVS outcome. Defect it catches: a gate, retry, or staging decision that the
 * pure-logic move changed. Why no stronger test covers it: the adapter tests in this file drive the same
 * decisions through the shipped pwr_touch.c; these pin the new pure API directly. */
static void test_pure_gates_retry_stage(void)
{
    pwr_touch_logic_t logic;
    pwr_touch_record_stage_t stage;
    pwr_touch_effects_t fx;
    pwr_touch_stage_out_t out;
    pwr_touch_retry_t retry;
    uint8_t candidate[PWR_TOUCH_RECORD_LEN];

    /* Status gates. */
    CHECK(pwr_touch_status_queue_ready(PWR_LINK_LINKED, true, true, false, 0));
    CHECK(pwr_touch_status_queue_ready(PWR_LINK_LINKED, true, false, true, PWR_TOUCH_STATUS_QUEUE - 1));
    CHECK(!pwr_touch_status_queue_ready(PWR_LINK_LINKED, true, false, true, PWR_TOUCH_STATUS_QUEUE));
    CHECK(!pwr_touch_status_queue_ready(PWR_LINK_LINKED, false, true, true, 0));
    CHECK(!pwr_touch_status_queue_ready(PWR_LINK_LINKED, true, false, false, 0));
    CHECK(!pwr_touch_status_queue_ready(PWR_LINK_ADVERTISE, true, true, true, 0));
    CHECK(pwr_touch_status_drain_ready(1, true, PWR_LINK_LINKED));
    CHECK(!pwr_touch_status_drain_ready(0, true, PWR_LINK_LINKED));
    CHECK(!pwr_touch_status_drain_ready(1, false, PWR_LINK_LINKED));
    CHECK(!pwr_touch_status_drain_ready(1, true, PWR_LINK_ADVERTISE));
    CHECK(pwr_touch_bind_accepts(PWR_LINK_ADVERTISE));
    CHECK(!pwr_touch_bind_accepts(PWR_LINK_LINKED));
    /* Retry: one success clears, three failures arm, the fourth exhausts. */
    pwr_touch_retry_init(&retry);
    CHECK(pwr_touch_retry_done(&retry, true, false, false, 100) == PWR_TOUCH_RETRY_NONE);
    CHECK(!retry.pending && retry.attempts == 0);
    CHECK(pwr_touch_retry_done(&retry, false, false, true, 100) == PWR_TOUCH_RETRY_ARMED);
    CHECK(retry.pending && retry.attempts == 1 && retry.due_us == 100 + PWR_TOUCH_TX_RETRY_US);
    CHECK(pwr_touch_retry_due(&retry, 100 + PWR_TOUCH_TX_RETRY_US));
    CHECK(!pwr_touch_retry_due(&retry, 100 + PWR_TOUCH_TX_RETRY_US - 1));
    CHECK(pwr_touch_retry_done(&retry, false, false, true, 200) == PWR_TOUCH_RETRY_ARMED);
    CHECK(pwr_touch_retry_done(&retry, false, false, true, 300) == PWR_TOUCH_RETRY_ARMED);
    CHECK(retry.attempts == 3);
    CHECK(pwr_touch_retry_done(&retry, false, false, true, 400) == PWR_TOUCH_RETRY_EXHAUSTED);
    CHECK(!retry.pending && retry.attempts == 0);
    pwr_touch_retry_init(&retry);
    CHECK(pwr_touch_retry_done(&retry, false, false, false, 100) == PWR_TOUCH_RETRY_NONE); /* Plain fail. */
    CHECK(!retry.pending);
    CHECK(pwr_touch_retry_done(&retry, false, true, false, 100) == PWR_TOUCH_RETRY_EXHAUSTED); /* Failed retry. */
    pwr_touch_retry_init(&retry);
    CHECK(pwr_touch_retry_done(&retry, false, true, true, 100) == PWR_TOUCH_RETRY_ARMED);
    CHECK(pwr_touch_retry_done(&retry, true, true, false, 200) == PWR_TOUCH_RETRY_NONE);
    CHECK(!retry.pending && retry.attempts == 0);
    pwr_touch_retry_init(&retry);
    CHECK(pwr_touch_retry_done(&retry, false, false, true, 100) == PWR_TOUCH_RETRY_ARMED);
    pwr_touch_retry_drop(&retry);
    CHECK(!retry.pending && retry.attempts == 0);
    /* Staging: a changed record writes, the durable write baselines, a repeat cancels. */
    memset(&logic, 0, sizeof(logic));
    memset(&stage, 0, sizeof(stage));
    memset(&stage.rec, 0, sizeof(stage.rec));
    stage.rec.addr[0] = 0x02; /* Unicast. */
    memcpy(stage.rec.ssid, "home", 5);
    memcpy(stage.rec.password, "secret", 7);
    stage.rec.channel = 6;
    stage.rec_valid = true;
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_stage(&logic, &stage, true, 1000, &fx, &out);
    CHECK(out.write && !out.cancel && !out.warn && !out.publish);
    CHECK(stage.have_blob && logic.persist_pending);
    pwr_touch_record_encode(&stage.rec, candidate);
    pwr_touch_record_staged_done(&stage, true);
    CHECK(stage.saved_known && !stage.have_blob);
    CHECK(memcmp(stage.saved, candidate, sizeof(candidate)) == 0);
    /* The same record again: already durable, so cancel and publish. */
    stage.rec_valid = true;
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_stage(&logic, &stage, true, 2000, &fx, &out);
    CHECK(out.cancel && out.publish && !out.write && !out.warn);
    CHECK(!stage.have_blob && !logic.persist_pending && logic.have_saved);
    /* An undecodable record warns and stages nothing. */
    stage.rec.channel = 0;
    stage.rec_valid = true;
    memset(&fx, 0, sizeof(fx));
    pwr_touch_record_stage(&logic, &stage, true, 3000, &fx, &out);
    CHECK(out.warn && !out.write && !out.cancel);
    CHECK(!stage.have_blob);
}

int main(void)
{
    RUN(test_aa_codec_golden);
    RUN(test_dispatch_tables);
    RUN(test_message_goldens);
    RUN(test_envelope_admission);
    RUN(test_connect_and_list);
    RUN(test_list_reply);
    RUN(test_record_matrix);
    RUN(test_unbind_refresh_and_shapes);
    RUN(test_command_mapping);
    RUN(test_credential_diagnostics);
    RUN(test_supervision);
    RUN(test_link_projection_table);
    RUN(test_local_unbind);
    RUN(test_bind_sweep);
    RUN(test_replacement_sweep);
    RUN(test_sweep_after_refresh);
    RUN(test_deadline_skips_gated_hop);
    RUN(test_hello_round);
    RUN(test_http_contact_only_from_learned_ip);
    RUN(test_cross_transport_duplicate);
    RUN(test_action_commit_requires_acceptance);
    RUN(test_http_mapping_failure_learns_nothing);
    RUN(test_record_wait_holds_hello_timeout);
    RUN(test_status_encoder);
    RUN(test_record_codec);
    RUN(test_adapter_unbind_discards_record);
    RUN(test_adapter_record_ota);
    RUN(test_adapter_unbind_retry);
    RUN(test_adapter_replacement_discards_record);
    RUN(test_adapter_queue_and_retry);
    RUN(test_adapter_reinstalls_peers_after_driver_restart);
    RUN(test_adapter_bind_drops_retry);
    RUN(test_adapter_bind_record_and_http);
    RUN(test_record_save_requires_decodable_blob);
    RUN(test_record_cancel_superseded_write);
    RUN(test_pure_gates_retry_stage);
    RUN(test_http_presence_expires_without_peer);
    REPORT();
}
