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
 *   packets only store their pixels, and the push that ends the frame still holds every earlier
 *   fragment. Defect caught: a per-packet commit that makes a split frame flicker, or a commit
 *   that publishes only the newest fragment.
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
 * - test_offsets: offset and pixel count, plus the back-buffer bound. The first pixel index is
 *   offset / channels, and pixels at or above PD_LED_MAX are ignored. Defect caught: a 32-bit
 *   divide that wraps a huge offset into the bar, or a clip that writes one pixel past the bar.
 *   The last-pixel case pins the boundary.
 * - test_configured_count: the configured LED count clip in docs/API.md, section "DDP receiver".
 *   A packet whose first pixel is at or past the configured count is ignored and changes nothing,
 *   and data past the count is dropped. Defect caught: a packet for pixels past a 25-pixel bar
 *   commits a black frame and takes over the light. No other case passes a count below PD_LED_MAX.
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
 *   with no change, the parser must read only the declared datagram, and it must write only the
 *   back buffer. Random payloads of 1..1500 bytes are cut to their exact size, so a read past the
 *   datagram is a sanitizer fault; a generated valid packet must assemble exactly the frame the
 *   documented rules give, over the whole back buffer and the push flag; and a generated datagram
 *   shorter than its length field must be ignored without a read past its end. Defect caught: an
 *   out-of-bounds read or write that the fixed cases miss, a shifted pixel, or a missing early
 *   reject. The whole-frame model and the per-size buffers are stronger than any fixed packet list.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pd_ddp_parse.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* Largest packet the tests build, header plus payload. */
#define PKT_MAX 1600
/* Fill bytes before and after the parser state in the generated-input loop. */
#define GUARD 32
/* Iterations of the generated-input loop; sized to keep the test under its 50 ms target with the sanitizers. */
#define FUZZ_ITERS 20000
/* Iterations of the generated valid-frame loop, each of which compares the whole pixel buffer. */
#define FRAME_ITERS 4000
/* Iterations of the generated truncated-datagram loop, each of which must be ignored. */
#define TRUNC_ITERS 4000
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
    return pd_ddp_rx_packet(rx, pkt, h + length, PD_LED_MAX);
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

/* Only the packet with the push flag commits once a push was seen, and the commit keeps every fragment. */
static void test_split_commit(void)
{
    /* Packet buffer and stream state of this test. */
    uint8_t pkt[PKT_MAX];
    pd_ddp_rx_t rx;
    /* Payload bytes of the four fragments, distinct so a dropped fragment cannot pass. */
    static const uint8_t frag0[9] = {0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19};
    static const uint8_t frag1[9] = {0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29};
    static const uint8_t frag2[3] = {0x31, 0x32, 0x33};
    static const uint8_t frag3[3] = {0x41, 0x42, 0x43};
    /* Header length of one packet of this test. */
    size_t h;

    pd_ddp_rx_reset(&rx);
    /* First packet: push, pixels 0..2. */
    h = put_hdr(pkt, 0x41, 0x0B, 1, 0, (uint16_t)sizeof(frag0));
    memcpy(pkt + h, frag0, sizeof(frag0));
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(frag0), PD_LED_MAX) == PD_DDP_COMMIT);
    /* Second packet: no push, pixels 3..5. */
    h = put_hdr(pkt, 0x40, 0x0B, 1, 9, (uint16_t)sizeof(frag1));
    memcpy(pkt + h, frag1, sizeof(frag1));
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(frag1), PD_LED_MAX) == PD_DDP_STORED);
    /* Third packet: no push, pixel 6. */
    h = put_hdr(pkt, 0x40, 0x0B, 1, 18, (uint16_t)sizeof(frag2));
    memcpy(pkt + h, frag2, sizeof(frag2));
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(frag2), PD_LED_MAX) == PD_DDP_STORED);
    /* Fourth packet: push, pixel 7. Its commit must publish the whole frame, not only its own pixel. */
    h = put_hdr(pkt, 0x41, 0x0B, 1, 21, (uint16_t)sizeof(frag3));
    memcpy(pkt + h, frag3, sizeof(frag3));
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(frag3), PD_LED_MAX) == PD_DDP_COMMIT);
    CHECK(px_is(&rx, 0, 0x11, 0x12, 0x13));
    CHECK(px_is(&rx, 1, 0x14, 0x15, 0x16));
    CHECK(px_is(&rx, 2, 0x17, 0x18, 0x19));
    CHECK(px_is(&rx, 3, 0x21, 0x22, 0x23));
    CHECK(px_is(&rx, 4, 0x24, 0x25, 0x26));
    CHECK(px_is(&rx, 5, 0x27, 0x28, 0x29));
    CHECK(px_is(&rx, 6, 0x31, 0x32, 0x33));
    CHECK(px_is(&rx, 7, 0x41, 0x42, 0x43));
    CHECK(px_is(&rx, 8, 0, 0, 0));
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
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(data), PD_LED_MAX) == PD_DDP_COMMIT);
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
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(data), PD_LED_MAX) == PD_DDP_COMMIT);
    CHECK(px_is(&rx, 0, 10, 11, 12));
    CHECK(px_is(&rx, 1, 13, 14, 15));
    CHECK(px_is(&rx, 2, 0, 0, 0));
    /* RGBW32 with seven bytes: one pixel and three bytes ignored. */
    pd_ddp_rx_reset(&rx);
    h = put_hdr(pkt, 0x41, 0x1B, 1, 0, (uint16_t)sizeof(data));
    memcpy(pkt + h, data, sizeof(data));
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(data), PD_LED_MAX) == PD_DDP_COMMIT);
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
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(two), PD_LED_MAX) == PD_DDP_COMMIT);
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

/* Packets are clipped to the configured LED count: a packet at or past it changes nothing, and data past it is dropped. */
static void test_configured_count(void)
{
    /* Packet buffer and stream state of this test. */
    uint8_t pkt[PKT_MAX];
    pd_ddp_rx_t rx;
    /* Two pixels that straddle the configured count of 25. */
    static const uint8_t straddle[6] = {0x11, 0x12, 0x13, 0x14, 0x15, 0x16};
    /* Header length of one packet of this test. */
    size_t h;

    /* A packet whose first pixel is the configured count is ignored: nothing changes, no commit, no push. */
    pd_ddp_rx_reset(&rx);
    h = put_hdr(pkt, 0x41, 0x0B, 1, 25u * 3u, (uint16_t)sizeof(straddle));
    memcpy(pkt + h, straddle, sizeof(straddle));
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(straddle), 25) == PD_DDP_IGNORED);
    CHECK(!rx.push_seen);
    CHECK(all_black(&rx));

    /* A packet past the configured count is ignored even though it lands inside the PD_LED_MAX buffer. */
    pd_ddp_rx_reset(&rx);
    h = put_hdr(pkt, 0x41, 0x0B, 1, 50u * 3u, (uint16_t)sizeof(straddle));
    memcpy(pkt + h, straddle, sizeof(straddle));
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(straddle), 25) == PD_DDP_IGNORED);
    CHECK(!rx.push_seen);
    CHECK(all_black(&rx));

    /* Data past the configured count is dropped: only pixel 24 lands. */
    pd_ddp_rx_reset(&rx);
    h = put_hdr(pkt, 0x41, 0x0B, 1, 24u * 3u, (uint16_t)sizeof(straddle));
    memcpy(pkt + h, straddle, sizeof(straddle));
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + sizeof(straddle), 25) == PD_DDP_COMMIT);
    CHECK(rx.push_seen);
    CHECK(px_is(&rx, 24, 0x11, 0x12, 0x13));
    CHECK(px_is(&rx, 25, 0, 0, 0));
    CHECK(px_is(&rx, 26, 0, 0, 0));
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
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + 3, PD_LED_MAX) == PD_DDP_IGNORED);
    CHECK(all_black(&rx) && !rx.push_seen);

    /* Length field at its maximum with header only. */
    pd_ddp_rx_reset(&rx);
    h = put_hdr(pkt, 0x41, 0x0B, 1, 0, 65535);
    CHECK(pd_ddp_rx_packet(&rx, pkt, h, PD_LED_MAX) == PD_DDP_IGNORED);
    CHECK(all_black(&rx) && !rx.push_seen);

    /* Timecode packet that claims six data bytes and holds five. This is the only truncated-timecode case:
     * test_timecode keeps the successful decode, and this test also covers ordinary and maximum claimed
     * lengths, so a second copy cannot catch a defect that this case misses. */
    pd_ddp_rx_reset(&rx);
    h = put_hdr(pkt, 0x51, 0x0B, 1, 0, 6);
    memset(pkt + h, 1, 5);
    CHECK(pd_ddp_rx_packet(&rx, pkt, h + 5, PD_LED_MAX) == PD_DDP_IGNORED);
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
    CHECK(pd_ddp_rx_packet(&rx, pkt, 9, PD_LED_MAX) == PD_DDP_IGNORED);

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

/* Returns true while both guard areas around the parser state keep their fill value. */
static bool guards_intact(const guarded_rx_t *g)
{
    for (size_t i = 0; i < GUARD; i++) {
        if (g->before[i] != GUARD_FILL || g->after[i] != GUARD_FILL) {
            return false;
        }
    }
    return true;
}

/* Returns the next pseudo-random 32-bit value and advances the caller's seed. */
static uint32_t next_rand(uint32_t *seed)
{
    *seed ^= *seed << 13;
    *seed ^= *seed >> 17;
    *seed ^= *seed << 5;
    return *seed;
}

/* True when the whole back buffer and the push flag match the documented rules for one accepted
 * RGB24 packet: pixels [first, end) hold the payload bytes and every other pixel is black. The
 * model is independent of the parser, so a stray write inside the pixel buffer or a write past its
 * end that lands on the push flag cannot pass. */
static bool frame_is(const pd_ddp_rx_t *rx, const uint8_t *data, size_t first, size_t end, bool push)
{
    for (size_t i = 0; i < PD_LED_MAX; i++) {
        /* Expected color of this pixel, black outside the written range. */
        uint8_t r = 0, g = 0, b = 0;

        if (i >= first && i < end) {
            /* Data bytes of this pixel inside the payload. */
            const uint8_t *p = data + (i - first) * 3u;

            r = p[0];
            g = p[1];
            b = p[2];
        }
        if (!px_is(rx, i, r, g, b)) {
            return false;
        }
    }
    return rx->push_seen == push;
}

/* Random payloads never read past their datagram, never write outside the back buffer, a generated
 * valid frame assembles exactly the documented pixels, and a datagram shorter than its length field
 * is rejected. */
static void test_generated_input(void)
{
    /* Guarded parser state, reused for each iteration. */
    static guarded_rx_t g;
    /* Generator seed, local so the loop does not depend on another test's state. */
    uint32_t seed = 0x9E3779B9u;

    for (int it = 0; it < FUZZ_ITERS; it++) {
        /* Length of this payload: any datagram that clears the fixed header. */
        size_t len = 1u + next_rand(&seed) % FUZZ_MAX;
        /* Payload allocated at its declared length, so a read past the datagram is a sanitizer fault. */
        uint8_t *buf = malloc(len);

        CHECK(buf != NULL);
        if (buf == NULL) {
            return;
        }
        for (size_t i = 0; i < len; i++) {
            buf[i] = (uint8_t)next_rand(&seed);
        }
        memset(&g, GUARD_FILL, sizeof(g));
        pd_ddp_rx_reset(&g.rx);

        /* Result of this payload. */
        pd_ddp_result_t r = pd_ddp_rx_packet(&g.rx, buf, len, PD_LED_MAX);

        CHECK(guards_intact(&g));

        /* True when the payload has the fixed header and version 1. */
        bool hdr_ok = len >= 10u && (buf[0] & 0xC0u) == 0x40u;
        if (!hdr_ok) {
            CHECK(r == PD_DDP_IGNORED);
        }
        if (r == PD_DDP_IGNORED) {
            CHECK(!g.rx.push_seen);
            CHECK(all_black(&g.rx));
        }
        free(buf);
    }

    for (int it = 0; it < FRAME_ITERS; it++) {
        /* First pixel of this packet and its pixel count before the clip, so the end often goes past the bar. */
        size_t first = next_rand(&seed) % PD_LED_MAX;
        size_t count = 1u + next_rand(&seed) % (PD_LED_MAX + 2u - first);
        /* True when this packet carries the push flag. */
        bool push = (next_rand(&seed) & 1u) != 0;
        /* Data length of this packet in bytes. */
        size_t len = count * 3u;
        /* Last pixel that the documented clip writes, exclusive. */
        size_t end = first + count > PD_LED_MAX ? PD_LED_MAX : first + count;
        /* Packet buffer with the fixed header and its exact payload. */
        uint8_t *pkt = malloc(10u + len);

        CHECK(pkt != NULL);
        if (pkt == NULL) {
            return;
        }
        /* Header length of this packet, always 10 without the timecode flag. */
        size_t h = put_hdr(pkt, push ? 0x41u : 0x40u, 0x0B, 1, (uint32_t)first * 3u, (uint16_t)len);

        for (size_t i = 0; i < len; i++) {
            pkt[h + i] = (uint8_t)next_rand(&seed);
        }
        memset(&g, GUARD_FILL, sizeof(g));
        pd_ddp_rx_reset(&g.rx);
        CHECK(pd_ddp_rx_packet(&g.rx, pkt, h + len, PD_LED_MAX) == PD_DDP_COMMIT);
        CHECK(frame_is(&g.rx, pkt + h, first, end, push));
        CHECK(guards_intact(&g));
        free(pkt);
    }

    for (int it = 0; it < TRUNC_ITERS; it++) {
        /* First pixel of this packet and its claimed pixel count before the clip. */
        size_t first = next_rand(&seed) % PD_LED_MAX;
        size_t count = 1u + next_rand(&seed) % 8u;
        /* Bytes that the length field claims beyond the datagram, 1..12. */
        size_t extra = 1u + next_rand(&seed) % 12u;
        /* Data length of this packet as the header claims it, in bytes. */
        size_t claimed = count * 3u;
        /* Payload bytes that the datagram really holds. */
        size_t held = claimed > extra ? claimed - extra : 0u;
        /* Datagram buffer of exactly the bytes the parser is told about. */
        uint8_t *pkt = malloc(10u + held);

        CHECK(pkt != NULL);
        if (pkt == NULL) {
            return;
        }
        /* Header length of this packet, always 10 without the timecode flag. */
        size_t h = put_hdr(pkt, 0x41, 0x0B, 1, (uint32_t)first * 3u, (uint16_t)claimed);

        for (size_t i = 0; i < held; i++) {
            pkt[h + i] = (uint8_t)next_rand(&seed);
        }
        memset(&g, GUARD_FILL, sizeof(g));
        pd_ddp_rx_reset(&g.rx);
        /* The datagram is shorter than its length field, so the packet is ignored and nothing is read past it. */
        CHECK(pd_ddp_rx_packet(&g.rx, pkt, h + held, PD_LED_MAX) == PD_DDP_IGNORED);
        CHECK(!g.rx.push_seen);
        CHECK(all_black(&g.rx));
        CHECK(guards_intact(&g));
        free(pkt);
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
    test_configured_count();
    test_length_guard();
    test_header_rules();
    test_reset();
    test_generated_input();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
