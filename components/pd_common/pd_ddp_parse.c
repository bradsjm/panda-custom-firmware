/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure parser of the DDP wire format. It reads one UDP payload, validates the header, and writes
 * the pixels that fall on this light bar into the back buffer of the stream. No ESP-IDF calls.
 *
 * Format reference: WLED wled00/e131.cpp and ESPAsyncE131.h. Header: flags, sequence, data type,
 * destination, 32-bit big-endian offset in bytes, 16-bit big-endian length in bytes. The timecode
 * flag adds four header bytes before the data.
 */
#include <string.h>

#include "pd_ddp_parse.h"

/** Length of the fixed DDP header, in bytes. */
#define DDP_HDR_LEN 10u
/** Extra header bytes with the timecode flag, in bytes. */
#define DDP_TIMECODE_LEN 4u
/** Bits of the flags byte that hold the protocol version. */
#define DDP_VER_MASK 0xC0u
/** Value of the version field for DDP version 1. */
#define DDP_VER_1 0x40u
/** Push flag: the back buffer is a complete frame to show. */
#define DDP_FLAG_PUSH 0x01u
/** Query flag: a request for data, not a frame. */
#define DDP_FLAG_QUERY 0x02u
/** Reply flag: an answer to a query, not a frame. */
#define DDP_FLAG_REPLY 0x04u
/** Storage flag: keep the pixels without showing them. */
#define DDP_FLAG_STORAGE 0x08u
/** Timecode flag: four extra header bytes before the data. */
#define DDP_FLAG_TIMECODE 0x10u
/** Control destination. It carries a command, not pixels. */
#define DDP_DEST_CONTROL 246u
/** Config destination. It carries configuration, not pixels. */
#define DDP_DEST_CONFIG 250u
/** Status destination. It carries status, not pixels. */
#define DDP_DEST_STATUS 251u

/** Reads one 16-bit big-endian value. */
static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

/** Reads one 32-bit big-endian value. */
static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/** Adds two 8-bit values and caps the sum at 255. */
static uint8_t add_cap(uint8_t a, uint8_t b)
{
    /* Sum in a wider type, so the cap check cannot wrap. */
    unsigned sum = (unsigned)a + b;
    return sum > 255u ? 255u : (uint8_t)sum;
}

void pd_ddp_rx_reset(pd_ddp_rx_t *rx)
{
    memset(rx, 0, sizeof(*rx));
}

pd_ddp_result_t pd_ddp_rx_packet(pd_ddp_rx_t *rx, const uint8_t *buf, size_t len, size_t led_count)
{
    /* Pixels this bar shows: the configured LED count, capped to the back buffer. */
    size_t limit = (led_count == 0 || led_count > PD_LED_MAX) ? PD_LED_MAX : led_count;
    if (len < DDP_HDR_LEN) {
        return PD_DDP_IGNORED;
    }
    /* Flags byte, data type, destination, byte offset, and data length of this packet. */
    uint8_t flags = buf[0];
    uint8_t dtype = buf[2];
    uint8_t dest = buf[3];
    uint32_t offset = rd32(buf + 4);
    size_t length = rd16(buf + 8);

    if ((flags & DDP_VER_MASK) != DDP_VER_1) {
        return PD_DDP_IGNORED;
    }
    if ((flags & (DDP_FLAG_QUERY | DDP_FLAG_REPLY)) != 0) {
        return PD_DDP_IGNORED;
    }
    if ((flags & DDP_FLAG_STORAGE) != 0 && (flags & DDP_FLAG_PUSH) == 0) {
        return PD_DDP_IGNORED;
    }
    if (dest == DDP_DEST_CONTROL || dest == DDP_DEST_CONFIG || dest == DDP_DEST_STATUS) {
        return PD_DDP_IGNORED;
    }
    /* Start of the data: the fixed header plus the timecode field when its flag is set. */
    size_t hdr = (flags & DDP_FLAG_TIMECODE) != 0 ? DDP_HDR_LEN + DDP_TIMECODE_LEN : DDP_HDR_LEN;
    if (len < hdr + length) {
        return PD_DDP_IGNORED;
    }
    /* Bytes per pixel: the data type high nibble 3 means RGBW32, all other types are RGB24. */
    size_t channels = ((dtype & 0x38u) >> 3) == 3u ? 4u : 3u;
    /* First pixel of this packet and its pixel count. The 64-bit math cannot wrap. */
    size_t first = (size_t)((uint64_t)offset / channels);
    size_t count = (size_t)((uint64_t)length / channels);
    if (first >= limit) {
        return PD_DDP_IGNORED;
    }
    /* Last pixel to write, clipped to the configured count. A partial last pixel is dropped by the division. */
    size_t end = first + count;
    if (end > limit) {
        end = limit;
    }
    if (end <= first) {
        return PD_DDP_IGNORED;
    }
    /* First data byte of this packet. */
    const uint8_t *src = buf + hdr;
    for (size_t px = first; px < end; px++) {
        /* Data byte of this pixel inside the payload. */
        const uint8_t *p = src + (px - first) * channels;
        if (channels == 4u) {
            /* White channel folded into the three color channels. */
            uint8_t w = p[3];
            rx->back[px].r = add_cap(p[0], w);
            rx->back[px].g = add_cap(p[1], w);
            rx->back[px].b = add_cap(p[2], w);
        } else {
            rx->back[px].r = p[0];
            rx->back[px].g = p[1];
            rx->back[px].b = p[2];
        }
    }
    if ((flags & DDP_FLAG_PUSH) != 0) {
        rx->push_seen = true;
        return PD_DDP_COMMIT;
    }
    return rx->push_seen ? PD_DDP_STORED : PD_DDP_COMMIT;
}
