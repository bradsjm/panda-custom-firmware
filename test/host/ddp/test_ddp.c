/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for the pure DDP packet parser in pd_ddp_parse.c: header rules, pixel writes,
 * stream commits, and a generated-input loop that checks the buffer bounds.
 *
 * Test justification. Each case protects the DDP receiver wire rules in docs/API.md, section
 * "DDP receiver". No other suite covers DDP; test/host/relay, fx, and printer test other modules.
 * - test_valid_push: wire format and the push rule. A push packet publishes a complete frame, so
 *   a valid RGB24 push frame must write pixels 0..n, commit, and set push_seen. Defect caught:
 *   the parser rejects a valid frame, shifts the pixels, or reports STORED. Without this case, a
 *   broken happy path still passes the reject cases.
 * - test_split_commit: push rule. Without the push flag, after the first packet of a stream,
 *   packets only store their pixels. Defect caught: a per-packet commit that makes a split frame
 *   flicker.
 * - test_pre_push_commit: push rule. Without the push flag, the first packet of a stream
 *   publishes its pixels. Defect caught: a stream whose first packets are never shown until a
 *   push arrives.
 * - test_timecode: wire format. The timecode flag adds four header bytes before the data. Defect
 *   caught: data read at byte 10 instead of 14. The matching length rejection case lives in
 *   test_length_guard, which also covers ordinary and maximum claimed lengths.
 * - test_rgbw_fold: data types and the RGBW fold. For RGBW, W is added to R, G, and B, and each
 *   channel caps at 255. Defect caught: W dropped, or the sum wrapped to 44 instead of 255.
 * - test_partial_pixel: offset and pixel count. The count is length / channels, and a partial
 *   last pixel is ignored. Defect caught: a read past the payload, or a garbage pixel from the
 *   partial bytes.
 * - test_offsets: offset and pixel count, plus the LED count limit. The first pixel index is
 *   offset / channels, and pixels at or above the configured LED count are ignored. Defect
 *   caught: a 32-bit divide that wraps a huge offset into the bar, or a clip that writes one
 *   pixel past the bar. The last-pixel case pins the boundary.
 * - test_length_guard: accepted packets. A payload shorter than the header, timecode bytes, and
 *   data length is ignored with no change; this includes the truncated timecode packet from
 *   test_timecode. Defect caught: trust in the length field that reads or writes past the payload.
 * - test_header_rules: accepted packets. Bad versions, query, reply, storage without push, and
 *   the control, config, and status destinations are ignored with no change. Defect caught: a
 *   query or control packet paints the bar, or a version check that accepts 0x00, 0x80, or 0xC0.
 *   The storage-with-push case pins the negative rule so the fix cannot reject all storage
 *   packets.
 * - test_reset: "Pixels that no packet wrote in the current stream are black" and the timeout
 *   rule that a new stream clears the stored pixels. Defect caught: stale pixels or push_seen
 *   that survive a new stream.
 * - test_generated_input: accepted packets and the buffer bound. An invalid payload is ignored
 *   with no change, the parser must read only the datagram, and it must write only the back
 *   buffer. Random payloads of 0..1500 bytes must never write outside back, and an invalid header
 *   must always return PD_DDP_IGNORED. Defect caught: an out-of-bounds write that the fixed cases
 *   miss, or a missing early reject. The guard areas and the two invariants are stronger than any
 *   fixed packet list.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pd_ddp_parse.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* Largest packet the tests build, header plus payload. */
#define PKT_MAX 1600
/* Fill bytes before and after the parser state in the generated-input loop. */
#define GUARD 32
/* Iterations of the generated-input loop; sized to keep the test under its 50 ms target with the sanitizers. */
#define FUZZ_ITERS 30000
/* Largest generated payload, in bytes. */
#define FUZZ_MAX 1500
/* Fill value of the guard areas. */
#define GUARD_FILL 0xA5u

/* True when pixel i holds the given color. */
static bool px_is(const pd_ddp_rx_t *rx, size_t i, uint8_t r, uint8_t g, uint8_t b)
{
    return rx->back[i].r == r && rx->back[i].g == g && rx->back[i].b == b;
}

/* True when every pixel of the back buffer is black. */
static bool all_black(const pd_ddp_rx_t *rx)
{
    for (size_t i = 0; i < PD_LED_MAX; i++) {
        if (rx->back[i].r != 0 || rx->back[i].g != 0 || rx->back[i].b != 0) {
            return false;
        }
    }
    return true;
}

/* Writes one DDP header and returns its length: 10 bytes, or 14 with the timecode flag. */
static size_t put_hdr(uint8_t *pkt, uint8_t flags, uint8_t dtype, uint8_t dest, uint32_t offset, uint16_t length)
{
    /* Length of the header of this packet. */
    size_t h = (flags & 0x10u) != 0 ? 14u : 10u;
    pkt[0] = flags;
    pkt[1] = 0x00;
    pkt[2] = dtype;
    pkt[3] = dest;
    pkt[4] = (uint8_t)(offset >> 24);
    pkt[5] = (uint8_t)(offset >> 16);
    pkt[6] = (uint8_t)(offset >> 8);
    pkt[7] = (uint8_t)offset;
    pkt[8] = (uint8_t)(length >> 8);
    pkt[9] = (uint8_t)length;
    if (h == 14u) {
        pkt[10] = 0x7Fu;
        pkt[11] = 0x00;
        pkt[12] = 0x00;
        pkt[13] = 0x00;
    }
    return h;
}

/* Sends one packet whose length field matches its payload. The payload bytes are 1, 2, 3, ... */
static pd_ddp_result_t send_payload(pd_ddp_rx_t *rx, uint8_t *pkt, uint8_t flags, uint8_t dtype, uint8_t dest,
                                    uint32_t offset, size_t length)
{
    /* Length of the header of this packet. */
    size_t h = put_hdr(pkt, flags, dtype, dest, offset, (uint16_t)length);
    for (size_t i = 0; i < length; i++) {
        pkt[h + i] = (uint8_t)(i + 1u);
    }
    return pd_ddp_rx_packet(rx, pkt, h + length);
}

/* A valid RGB24 push frame writes its pixels and commits. */
static void test_valid_push(void)
{
    /* Packet buffer and stream state of this test. */
    uint8_t pkt[PKT_MAX];
    pd_ddp_rx_t rx;
    pd_ddp_rx_reset(&rx);
    CHECK(send_payload(&rx, pkt, 0x41, 0x0B, 1, 0, 6) == PD_DDP_COMMIT);
    CHECK(rx.push_seen);
    CHECK(px_is(&rx, 0, 1, 2, 3));
    CHECK(px_is(&rx, 1, 4, 5, 6));
    CHECK(px_is(&rx, 2, 0, 0, 0));
}

/* Only the packet with the push flag commits once a push was seen. */
static void test_split_commit(void)
{
    /* Packet buffer and stream state of this test. */
    uint8_t pkt[PKT_MAX];
    pd_ddp_rx_t rx;
    pd_ddp_rx_reset(&rx);
    /* First packet: push, pixels 0..2. */
    CHECK(send_payload(&rx, pkt, 0x41, 0x0B, 1, 0, 9) == PD_DDP_COMMIT);
    /* Second packet: no push, pixels 3..5. */
    CHECK(send_payload(&rx, pkt, 0x40, 0x0B, 1, 9, 9) == PD_DDP_STORED);
    CHECK(px_is(&rx, 3, 1, 2, 3));
    CHECK(px_is(&rx, 4, 4, 5, 6));
    CHECK(px_is(&rx, 5, 7, 8, 9));
    /* Third packet: no push, pixel 6. */
    CHECK(send_payload(&rx, pkt, 0x40, 0x0B, 1, 18, 3) == PD_DDP_STORED);
    CHECK(px_is(&rx, 6, 1, 2, 3));
    /* Fourth packet: push, pixel 7. */
    CHECK(send_payload(&rx, pkt, 0x41, 0x0B, 1, 21, 3) == PD_DDP_COMMIT);
    CHECK(px_is(&rx, 7, 1, 2, 3));
}

/* Before the first push, every non-push packet commits. */
static void test_pre_push_commit(void)
{
    /* Packet buffer and stream state of this test. */
    uint8_t pkt[PKT_MAX];
    pd_ddp_rx_t rx;
    pd_ddp_rx_reset(&rx);
    CHECK(send_payload(&rx, pkt, 0x40, 0x0B, 1, 0, 3) == PD_DDP_COMMIT);
    CHECK(!rx.push_seen);
    CHECK(send_payload(&rx, pkt, 0x40, 0x0B, 1, 3, 3) == PD_DDP_COMMIT);
    CHECK(!rx.push_seen);
    CHECK(px_is(&rx, 0, 1, 2, 3));
    CHECK(px_is(&rx, 1, 1, 2, 3));
}

/* The timecode flag adds four header bytes before the data. */
static void test_timecode(void)
{
    /* Packet buffer and stream state of this test. */
    uint8_t pkt[PKT_MAX];
    pd_ddp_rx_t rx;
    pd_ddp_rx_reset(&rx);
    CHECK(send_payload(&rx, pkt, 0x51, 0x0B, 255, 0, 6) == PD_DDP_COMMIT);
    CHECK(px_is(&rx, 0, 1, 2, 3));
    CHECK(px_is(&rx, 1, 4, 5, 6));
}

/* RGBW32 adds the white channel to red, green, and blue, capped at 255. */
static void test_rgbw_fold(void)
{
    /* Packet buffer, stream state, and one RGBW pixel pair of this test. */
    uint8_t pkt[PKT_MAX];
    pd_ddp_rx_t rx;
    uint8_t data[8] = {200, 10, 20, 100, 1, 2, 3, 4};
    pd_ddp_rx_reset(&rx);
    /* Header length of this packet. */
    size_t h = put_hdr(pkt, 0x41, 0x1B, 1, 0, (uint16_t)sizeof(data));
    memcpy(pkt + h, data, sizeof(data));
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(data)) == PD_DDP_COMMIT);
    CHECK(px_is(&rx, 0, 255, 110, 120));
    CHECK(px_is(&rx, 1, 5, 6, 7));
}

/* A partial last pixel is ignored. */
static void test_partial_pixel(void)
{
    /* Packet buffer, stream state, and one payload with two trailing bytes of this test. */
    uint8_t pkt[PKT_MAX];
    pd_ddp_rx_t rx;
    uint8_t data[7] = {10, 11, 12, 13, 14, 15, 99};
    pd_ddp_rx_reset(&rx);
    /* Header length of this packet. */
    size_t h = put_hdr(pkt, 0x41, 0x0B, 1, 0, (uint16_t)sizeof(data));
    memcpy(pkt + h, data, sizeof(data));
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(data)) == PD_DDP_COMMIT);
    CHECK(px_is(&rx, 0, 10, 11, 12));
    CHECK(px_is(&rx, 1, 13, 14, 15));
    CHECK(px_is(&rx, 2, 0, 0, 0));
    /* RGBW32 with seven bytes: one pixel and three bytes ignored. */
    pd_ddp_rx_reset(&rx);
    h = put_hdr(pkt, 0x41, 0x1B, 1, 0, (uint16_t)sizeof(data));
    memcpy(pkt + h, data, sizeof(data));
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(data)) == PD_DDP_COMMIT);
    CHECK(px_is(&rx, 0, 23, 24, 25));
    CHECK(px_is(&rx, 1, 0, 0, 0));
}

/* Offsets at and past the bar are clipped or ignored, without a 32-bit wrap. */
static void test_offsets(void)
{
    /* Packet buffer and stream state of this test. */
    uint8_t pkt[PKT_MAX];
    pd_ddp_rx_t rx;
    uint8_t two[6] = {9, 8, 7, 6, 5, 4};
    /* Header length of the boundary packet. */
    size_t h;

    /* Offset of the last pixel: only pixel PD_LED_MAX - 1 lands. */
    pd_ddp_rx_reset(&rx);
    h = put_hdr(pkt, 0x41, 0x0B, 1, (uint32_t)(PD_LED_MAX - 1) * 3u, (uint16_t)sizeof(two));
    memcpy(pkt + h, two, sizeof(two));
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(two)) == PD_DDP_COMMIT);
    CHECK(px_is(&rx, PD_LED_MAX - 1, 9, 8, 7));
    CHECK(px_is(&rx, PD_LED_MAX - 2, 0, 0, 0));

    /* Offset of the first pixel after the bar: nothing lands. */
    pd_ddp_rx_reset(&rx);
    CHECK(send_payload(&rx, pkt, 0x41, 0x0B, 1, (uint32_t)PD_LED_MAX * 3u, 6) == PD_DDP_IGNORED);
    CHECK(!rx.push_seen);
    CHECK(all_black(&rx));

    /* Offset near UINT32_MAX with RGB24: no wrap into the bar. */
    pd_ddp_rx_reset(&rx);
    CHECK(send_payload(&rx, pkt, 0x41, 0x0B, 1, 0xFFFFFFFFu, 1500) == PD_DDP_IGNORED);
    CHECK(!rx.push_seen);
    CHECK(all_black(&rx));

    /* Offset near UINT32_MAX with RGBW32: same rule. */
    pd_ddp_rx_reset(&rx);
    CHECK(send_payload(&rx, pkt, 0x41, 0x1B, 1, 0xFFFFFFF0u, 4) == PD_DDP_IGNORED);
    CHECK(!rx.push_seen);
    CHECK(all_black(&rx));
}

/* A length field larger than the datagram is rejected. */
static void test_length_guard(void)
{
    /* Packet buffer and stream state of this test. */
    uint8_t pkt[PKT_MAX];
    pd_ddp_rx_t rx;
    /* Header length of this packet. */
    size_t h;

    /* Header claims six data bytes, the datagram holds three. */
    pd_ddp_rx_reset(&rx);
    h = put_hdr(pkt, 0x41, 0x0B, 1, 0, 6);
    memset(pkt + h, 1, 3);
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + 3) == PD_DDP_IGNORED);
    CHECK(all_black(&rx) && !rx.push_seen);

    /* Length field at its maximum with header only. */
    pd_ddp_rx_reset(&rx);
    h = put_hdr(pkt, 0x41, 0x0B, 1, 0, 65535);
    CHECK(pd_ddp_rx_packet(&rx, pkt, h) == PD_DDP_IGNORED);
    CHECK(all_black(&rx) && !rx.push_seen);

    /* Timecode packet that claims six data bytes and holds five. This is the only truncated-timecode case:
     * test_timecode keeps the successful decode, and this test also covers ordinary and maximum claimed
     * lengths, so a second copy cannot catch a defect that this case misses. */
    pd_ddp_rx_reset(&rx);
    h = put_hdr(pkt, 0x51, 0x0B, 1, 0, 6);
    memset(pkt + h, 1, 5);
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + 5) == PD_DDP_IGNORED);
    CHECK(all_black(&rx) && !rx.push_seen);
}

/* Invalid versions, queries, replies, storage, and control destinations are ignored. */
static void test_header_rules(void)
{
    /* Packet buffer and stream state of this test. */
    uint8_t pkt[PKT_MAX];
    pd_ddp_rx_t rx;
    pd_ddp_rx_reset(&rx);

    /* Shorter than the fixed header. */
    memset(pkt, 0x41, 9);
    CHECK(pd_ddp_rx_packet(&rx, pkt, 9) == PD_DDP_IGNORED);

    /* Version 0, 2, and 3. */
    CHECK(send_payload(&rx, pkt, 0x01, 0x0B, 1, 0, 3) == PD_DDP_IGNORED);
    CHECK(send_payload(&rx, pkt, 0x80, 0x0B, 1, 0, 3) == PD_DDP_IGNORED);
    CHECK(send_payload(&rx, pkt, 0xC1, 0x0B, 1, 0, 3) == PD_DDP_IGNORED);

    /* Query and reply, with and without push. */
    CHECK(send_payload(&rx, pkt, 0x42, 0x0B, 1, 0, 3) == PD_DDP_IGNORED);
    CHECK(send_payload(&rx, pkt, 0x43, 0x0B, 1, 0, 3) == PD_DDP_IGNORED);
    CHECK(send_payload(&rx, pkt, 0x44, 0x0B, 1, 0, 3) == PD_DDP_IGNORED);
    CHECK(send_payload(&rx, pkt, 0x45, 0x0B, 1, 0, 3) == PD_DDP_IGNORED);

    /* Storage without push. */
    CHECK(send_payload(&rx, pkt, 0x48, 0x0B, 1, 0, 3) == PD_DDP_IGNORED);

    /* Control, config, and status destinations. */
    CHECK(send_payload(&rx, pkt, 0x41, 0x0B, 246, 0, 3) == PD_DDP_IGNORED);
    CHECK(send_payload(&rx, pkt, 0x41, 0x0B, 250, 0, 3) == PD_DDP_IGNORED);
    CHECK(send_payload(&rx, pkt, 0x41, 0x0B, 251, 0, 3) == PD_DDP_IGNORED);

    /* Nothing above changed the stream. */
    CHECK(all_black(&rx) && !rx.push_seen);

    /* Storage with push is a normal push frame. */
    CHECK(send_payload(&rx, pkt, 0x49, 0x0B, 1, 0, 3) == PD_DDP_COMMIT);
    CHECK(px_is(&rx, 0, 1, 2, 3));

    /* Destination all is accepted. */
    pd_ddp_rx_reset(&rx);
    CHECK(send_payload(&rx, pkt, 0x41, 0x0B, 255, 0, 3) == PD_DDP_COMMIT);
}

/* Reset clears the pixels and the push state. */
static void test_reset(void)
{
    /* Packet buffer and stream state of this test. */
    uint8_t pkt[PKT_MAX];
    pd_ddp_rx_t rx;
    pd_ddp_rx_reset(&rx);
    CHECK(send_payload(&rx, pkt, 0x41, 0x0B, 1, 0, 6) == PD_DDP_COMMIT);
    CHECK(!all_black(&rx));
    pd_ddp_rx_reset(&rx);
    CHECK(all_black(&rx));
    CHECK(!rx.push_seen);
}

/* Parser state with fill bytes on both sides, for the generated-input loop. */
typedef struct {
    uint8_t before[GUARD]; /**< Fill bytes before the parser state. */
    pd_ddp_rx_t rx;        /**< Parser state under test. */
    uint8_t after[GUARD];  /**< Fill bytes after the parser state. */
} guarded_rx_t;

/* Generator state of the generated-input loop. */
static uint32_t g_seed = 0x9E3779B9u;

/* Returns the next pseudo-random 32-bit value. */
static uint32_t next_rand(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}

/* Random payloads never write outside the back buffer. Invalid headers are ignored. */
static void test_generated_input(void)
{
    /* Guarded parser state, reused for each iteration. */
    static guarded_rx_t g;
    /* Payload of the current iteration. */
    uint8_t buf[FUZZ_MAX];

    for (int it = 0; it < FUZZ_ITERS; it++) {
        /* Length of this payload. */
        size_t len = next_rand() % (FUZZ_MAX + 1u);
        for (size_t i = 0; i < len; i++) {
            buf[i] = (uint8_t)next_rand();
        }
        memset(&g, GUARD_FILL, sizeof(g));
        pd_ddp_rx_reset(&g.rx);

        /* Result of this payload. */
        pd_ddp_result_t r = pd_ddp_rx_packet(&g.rx, buf, len);

        /* True while both guard areas keep their fill value. */
        bool intact = true;
        for (size_t i = 0; i < GUARD; i++) {
            if (g.before[i] != GUARD_FILL || g.after[i] != GUARD_FILL) {
                intact = false;
            }
        }
        CHECK(intact);

        /* True when the payload has the fixed header and version 1. */
        bool hdr_ok = len >= 10u && (buf[0] & 0xC0u) == 0x40u;
        if (!hdr_ok) {
            CHECK(r == PD_DDP_IGNORED);
        }
        if (r == PD_DDP_IGNORED) {
            CHECK(!g.rx.push_seen);
            CHECK(all_black(&g.rx));
        }
    }
}

int main(void)
{
    test_valid_push();
    test_split_commit();
    test_pre_push_commit();
    test_timecode();
    test_rgbw_fold();
    test_partial_pixel();
    test_offsets();
    test_length_guard();
    test_header_rules();
    test_reset();
    test_generated_input();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
