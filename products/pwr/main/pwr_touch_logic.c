/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure Panda Touch link logic. See pwr_touch_logic.h.
 * Owner: PWR logic.
 */
#include <stdint.h>
#include <string.h>

#include "pwr_touch_logic.h"

/** Version byte of the current peer record blob. */
#define TOUCH_RECORD_VERSION2 2
/** Version byte of the legacy peer record blob. */
#define TOUCH_RECORD_VERSION1 1
/** Highest legal channel number. */
#define TOUCH_CHANNEL_MAX 14

/** One broadcast address. */
static const uint8_t k_broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
/** One all-zero address. */
static const uint8_t k_zero[6] = {0, 0, 0, 0, 0, 0};

/* ------------------------------------------------------------------------------------------
 * Small helpers
 * ---------------------------------------------------------------------------------------- */

/** Returns true when two addresses are equal. */
static bool addr_eq(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, 6) == 0;
}

/** Returns true when an address can be a unicast station: nonzero and the multicast bit clear. */
static bool addr_unicast(const uint8_t *a)
{
    return !addr_eq(a, k_zero) && (a[0] & 1u) == 0;
}

/** Returns true when a field holds a NUL within its bounds. */
static bool field_terminated(const uint8_t *field, size_t cap)
{
    return memchr(field, 0, cap) != NULL;
}

/** Clears an effects record. */
static void fx_clear(pwr_touch_effects_t *out)
{
    memset(out, 0, sizeof(*out));
}

/** Appends a transmission while a slot is free. */
static void tx_add(pwr_touch_effects_t *out, pwr_touch_tx_kind_t kind, const uint8_t *dest)
{
    pwr_touch_tx_t *t; /* Slot to fill. */

    if (out->tx_count >= sizeof(out->tx) / sizeof(out->tx[0])) {
        return;
    }
    t = &out->tx[out->tx_count++];
    t->kind = kind;
    memcpy(t->dest, dest, 6);
}

/** Records one HTTP contact from the learned Touch address. Defined with the HTTP path. */
static void http_contact(pwr_touch_logic_t *s, int64_t at_us, pwr_touch_effects_t *out);

/** Issues one network manager request with a fresh generation. */
static void net_request(pwr_touch_logic_t *s, pwr_touch_effects_t *out, pwr_touch_net_mode_t mode, uint8_t channel)
{
    s->net_gen++;
    out->net_valid = true;
    out->net.generation = s->net_gen;
    out->net.mode = mode;
    out->net.channel = channel;
}

/** Clears the advertisement peer list. */
static void advert_clear(pwr_touch_logic_t *s)
{
    memset(s->advert, 0, sizeof(s->advert));
}

/** Appends one address to the advertisement list. A duplicate or a full list is ignored. */
static void advert_append(pwr_touch_logic_t *s, const uint8_t addr[6])
{
    uint8_t count = s->advert[0]; /* Current count. */
    uint8_t i;                    /* Entry index. */

    for (i = 0; i < count && i < PWR_TOUCH_ADVERT_MAX; i++) {
        if (addr_eq(s->advert + 1 + i * 6, addr)) {
            return;
        }
    }
    if (count >= PWR_TOUCH_ADVERT_MAX) {
        return;
    }
    memcpy(s->advert + 1 + count * 6, addr, 6);
    s->advert[0] = (uint8_t)(count + 1u);
}

/** Returns true when the peer list of a 77-byte body holds addr. */
static bool list_has(const uint8_t body[PWR_TOUCH_ADVERT_BODY], const uint8_t addr[6])
{
    uint8_t count = body[0]; /* Declared count. */
    uint8_t i;               /* Entry index. */

    if (count > PWR_TOUCH_ADVERT_MAX) {
        count = PWR_TOUCH_ADVERT_MAX;
    }
    for (i = 0; i < count; i++) {
        if (addr_eq(body + 1 + i * 6, addr)) {
            return true;
        }
    }
    return false;
}

/** Returns true when the address list of the advertisement holds addr. */
bool pwr_touch_logic_list_has(const pwr_touch_logic_t *s, const uint8_t addr[6])
{
    return list_has(s->advert, addr);
}

/** Marks the state dirty. */
static void publish(pwr_touch_effects_t *out)
{
    out->publish = true;
}

/** Updates the radio channel that envelope byte 4 carries. */
static void note_channel(pwr_touch_logic_t *s, uint8_t channel)
{
    if (channel >= 1 && channel <= TOUCH_CHANNEL_MAX) {
        s->channel = channel;
    }
}

/* ------------------------------------------------------------------------------------------
 * Codecs
 * ---------------------------------------------------------------------------------------- */

/** Returns the CRC-16/MODBUS of data. */
uint16_t pwr_touch_crc16(const uint8_t *data, size_t n)
{
    uint16_t crc = 0xFFFF; /* CRC register. */
    size_t i;              /* Byte index. */
    int bit;               /* Bit index. */

    for (i = 0; i < n; i++) {
        crc ^= data[i];
        for (bit = 0; bit < 8; bit++) {
            crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0xA001u) : (uint16_t)(crc >> 1);
        }
    }
    return crc;
}

/** Decodes and checks the envelope rules. */
bool pwr_touch_decode_envelope(const uint8_t *data, size_t n, pwr_touch_envelope_t *out)
{
    size_t body_len; /* Declared body length. */

    if (data == NULL || out == NULL || n < PWR_TOUCH_ENV_LEN) {
        return false;
    }
    body_len = data[11];
    out->type = data[0];
    out->state = data[1];
    out->magic = data[2];
    out->sender_class = data[3];
    out->flags = data[4];
    memcpy(out->dest, data + 5, 6);
    out->body_len = (uint8_t)body_len;
    out->body = NULL;
    if (body_len != 0) {
        if (body_len > n - PWR_TOUCH_ENV_LEN) {
            return false; /* The declared body is not present: no defined bytes to read. */
        }
        out->body = data + PWR_TOUCH_ENV_LEN;
    }
    return true;
}

/** Fills the generic command fields from one validated frame. */
static void command_fill(pwr_touch_command_t *c, const uint8_t *frame, uint8_t frame_len)
{
    memset(c, 0, sizeof(*c));
    c->cmd = frame[1];
    c->n = frame[2];
    c->frame_len = frame_len;
    c->payload = c->n != 0 ? frame + 3 : NULL;
    switch (c->cmd) {
    case 1:
        c->kind = PWR_TOUCH_CMD_POLL;
        break;
    case 2:
        c->kind = PWR_TOUCH_CMD_SET;
        if (c->n >= 2) {
            c->selector = frame[3];
            c->value = frame[4];
        }
        break;
    case 3:
        c->kind = PWR_TOUCH_CMD_LIMIT;
        if (c->n >= 2) {
            c->selector = frame[3];
            c->value = frame[4];
            c->degrees_c = (uint8_t)(frame[4] >> 1);
        }
        break;
    case 4:
        c->kind = PWR_TOUCH_CMD_DURATION;
        if (c->n >= 4) {
            c->seconds = (uint32_t)frame[3] | ((uint32_t)frame[4] << 8) | ((uint32_t)frame[5] << 16) |
                         ((uint32_t)frame[6] << 24);
        }
        break;
    case 5:
        c->kind = PWR_TOUCH_CMD_ENERGY_RESET;
        break;
    case 8:
        c->kind = PWR_TOUCH_CMD_CREDENTIALS;
        break;
    default:
        c->kind = PWR_TOUCH_CMD_UNKNOWN;
        break;
    }
}

/** Applies the stock AA rules to one frame of available bytes. Returns false and *why on failure. */
static bool aa_validate(const uint8_t *frame, size_t available, uint8_t frame_len, pwr_touch_reason_t *why)
{
    uint8_t n;       /* Declared payload length. */
    uint16_t crc;    /* Computed CRC. */
    size_t crc_at;   /* First CRC byte. */

    *why = PWR_TOUCH_REASON_FRAME;
    if (frame == NULL || frame_len <= 6 || (size_t)frame_len > available) {
        return false;
    }
    if (frame[0] != 0xAA) {
        return false;
    }
    if (frame[frame_len - 2] != 0x5A || frame[frame_len - 1] != 0xA5) {
        return false;
    }
    if (frame[1] > 8) {
        *why = PWR_TOUCH_REASON_UNKNOWN_CMD;
        return false;
    }
    n = frame[2];
    crc_at = (size_t)n + 3u;
    if (crc_at + 1u >= available) {
        *why = PWR_TOUCH_REASON_CRC; /* The declared CRC positions are not present in the backing storage. */
        return false;
    }
    crc = pwr_touch_crc16(frame + 1, (size_t)n + 2u);
    if (frame[crc_at] != (uint8_t)(crc & 0xFFu) || frame[crc_at + 1u] != (uint8_t)(crc >> 8)) {
        *why = PWR_TOUCH_REASON_CRC;
        return false;
    }
    *why = PWR_TOUCH_REASON_NONE;
    return true;
}

/** Decodes one AA frame of exactly n bytes. */
bool pwr_touch_decode_frame(const uint8_t *data, size_t n, pwr_touch_command_t *out)
{
    pwr_touch_reason_t why; /* Validation result. */
    pwr_touch_command_t c;  /* Result under construction. */

    if (n > 255 || !aa_validate(data, n, (uint8_t)n, &why)) {
        return false;
    }
    command_fill(&c, data, (uint8_t)n);
    if (out != NULL) {
        *out = c;
    }
    return true;
}

/** Decodes with independent logical length and backing storage, then applies the transport table. */
int pwr_touch_decode_dispatch(const uint8_t *frame, size_t available, uint8_t frame_len, bool http,
                              pwr_touch_command_t *out)
{
    pwr_touch_reason_t why; /* Validation result. */
    pwr_touch_command_t c;  /* Result under construction. */
    uint8_t cmd;            /* Command number. */

    if (!aa_validate(frame, available, frame_len, &why)) {
        return -1;
    }
    cmd = frame[1];
    if (http) {
        if (cmd != 2 && cmd != 3 && cmd != 4 && cmd != 5 && cmd != 8) {
            return -1;
        }
    } else if (cmd != 1 && cmd != 2 && cmd != 3 && cmd != 4 && cmd != 5 && cmd != 8) {
        return -1;
    }
    command_fill(&c, frame, frame_len);
    if (out != NULL) {
        *out = c;
    }
    return 0;
}

/** Returns true when the link may queue an immutable status reply. */
bool pwr_touch_status_queue_ready(pwr_link_state_t wire, bool peer_ready, bool alive, bool station_up,
                                  unsigned queued)
{
    if (wire != PWR_LINK_LINKED || !peer_ready) {
        return false;
    }
    if (!alive && !station_up) {
        return false; /* The stock reply gate: alive or station connected. */
    }
    return queued < PWR_TOUCH_STATUS_QUEUE;
}

/** Returns true when the status drain may send the head reply. */
bool pwr_touch_status_drain_ready(unsigned queued, bool transport_ready, pwr_link_state_t wire)
{
    return queued > 0 && transport_ready && wire == PWR_LINK_LINKED;
}

/** Returns true when a bind start opens the advertisement window. */
bool pwr_touch_bind_accepts(pwr_link_state_t wire)
{
    return wire == PWR_LINK_ADVERTISE;
}

/** Clears the retry. */
void pwr_touch_retry_init(pwr_touch_retry_t *r)
{
    if (r == NULL) {
        return;
    }
    r->pending = false;
    r->attempts = 0;
    r->due_us = 0;
}

/** Advances the retry on one send completion. */
pwr_touch_retry_done_t pwr_touch_retry_done(pwr_touch_retry_t *r, bool ok, bool is_retry, bool retryable,
                                            int64_t now_us)
{
    if (r == NULL) {
        return PWR_TOUCH_RETRY_NONE;
    }
    if (ok) {
        if (is_retry) {
            r->pending = false;
            r->attempts = 0;
        }
        return PWR_TOUCH_RETRY_NONE;
    }
    if (retryable) {
        if (r->attempts < PWR_TOUCH_TX_RETRIES) {
            r->attempts++;
            r->pending = true;
            r->due_us = now_us + PWR_TOUCH_TX_RETRY_US;
            return PWR_TOUCH_RETRY_ARMED;
        }
    } else if (!is_retry) {
        return PWR_TOUCH_RETRY_NONE; /* A failed first attempt counts and moves on. */
    }
    r->pending = false;
    r->attempts = 0;
    return PWR_TOUCH_RETRY_EXHAUSTED;
}

/** Returns true when an armed retry is due. */
bool pwr_touch_retry_due(const pwr_touch_retry_t *r, int64_t now_us)
{
    return r != NULL && r->pending && now_us >= r->due_us;
}

/** Drops an armed retry without an attempt. */
void pwr_touch_retry_drop(pwr_touch_retry_t *r)
{
    if (r == NULL) {
        return;
    }
    r->pending = false;
    r->attempts = 0;
}

/** Stages one captured raw record and completes the raw 04/04 record application. */
void pwr_touch_record_stage(pwr_touch_logic_t *s, pwr_touch_record_stage_t *st, bool accepted, int64_t now_us,
                            pwr_touch_effects_t *fx, pwr_touch_stage_out_t *out)
{
    bool durable_match = false; /* The accepted record equals the durable one: no write is needed. */

    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (s == NULL || st == NULL || fx == NULL || out == NULL) {
        return;
    }
    if (st->rec_valid) {
        uint8_t candidate[PWR_TOUCH_RECORD_LEN]; /* Encoded record before it may replace a pending write. */

        pwr_touch_record_encode(&st->rec, candidate);
        if (!pwr_touch_record_decode(candidate, sizeof(candidate), NULL, NULL)) {
            /* A record that the boot decoder would reject must never reach NVS. */
            out->warn = true;
        } else if (!st->saved_known || memcmp(candidate, st->saved, sizeof(st->saved)) != 0) {
            memcpy(st->blob, candidate, sizeof(st->blob)); /* Keep an outstanding write intact until here. */
            st->have_blob = true;
            out->write = true;
            s->persist_pending = true;
        } else {
            /* The accepted record is already durable: drop a superseded write or erase so flash cannot end older,
             * and clear the pending state that the link completion sets, so an identical re-bind reports saved. */
            st->have_blob = false;
            out->cancel = true;
            s->persist_pending = false;
            durable_match = true;
        }
        /* A linked 03/05 refresh has no hello completion. A sweep can start while the driver applies it. */
        if (accepted && !out->warn && !s->rec_pending) {
            pwr_touch_peer_t *peer = s->have_previous ? &s->previous : &s->peer; /**< Peer retained across the sweep. */
            if ((s->have_previous || s->wire_state == PWR_LINK_LINKED) && addr_eq(peer->addr, st->rec.addr)) {
                peer->channel = st->rec.channel;
            }
        }
        st->rec_valid = false; /* The record is copied; another RECORD action captures the next one. */
    }
    pwr_touch_logic_record_applied(s, accepted, now_us, fx);
    if (durable_match) {
        /* The accepted record is the durable one: the failed or armed operation left no pending state behind. */
        s->persist_pending = false;
        s->persist_error = false;
        s->have_saved = true;
        out->publish = true;
    }
}

/** Records one NVS write or erase outcome in the staging. */
void pwr_touch_record_staged_done(pwr_touch_record_stage_t *st, bool ok)
{
    if (st == NULL) {
        return;
    }
    if (ok) {
        if (st->have_blob) {
            memcpy(st->saved, st->blob, sizeof(st->saved)); /* A durable write: an identical record is skipped. */
            st->saved_known = true;
        } else {
            st->saved_known = false; /* A durable erase: no stored record remains to compare. */
        }
        st->have_blob = false;
    }
}

/** Writes an AA frame. */
size_t pwr_touch_encode_frame(uint8_t cmd, const uint8_t *body, size_t n, uint8_t *out, size_t capacity)
{
    uint16_t crc; /* Frame CRC. */

    if (out == NULL || n > 255 || (n != 0 && body == NULL) || capacity < n + PWR_TOUCH_FRAME_OVERHEAD) {
        return 0;
    }
    out[0] = 0xAA;
    out[1] = cmd;
    out[2] = (uint8_t)n;
    if (n != 0) {
        memcpy(out + 3, body, n);
    }
    crc = pwr_touch_crc16(out + 1, n + 2);
    out[3 + n] = (uint8_t)(crc & 0xFFu); /* Low byte first. */
    out[4 + n] = (uint8_t)(crc >> 8);
    out[5 + n] = 0x5A;
    out[6 + n] = 0xA5;
    return n + PWR_TOUCH_FRAME_OVERHEAD;
}

/** Validates a credential record and copies the strings. */
bool pwr_touch_decode_credentials(const uint8_t *rec, size_t n, pwr_touch_credentials_t *out)
{
    if (rec == NULL || n != PWR_TOUCH_CRED_LEN) {
        return false;
    }
    if (!field_terminated(rec, PWR_TOUCH_SSID_FIELD) ||
        !field_terminated(rec + PWR_TOUCH_SSID_FIELD, PWR_TOUCH_PASS_FIELD)) {
        return false;
    }
    if (out != NULL) {
        memcpy(out->ssid, rec, PWR_TOUCH_SSID_FIELD);
        memcpy(out->password, rec + PWR_TOUCH_SSID_FIELD, PWR_TOUCH_PASS_FIELD);
    }
    return true;
}

/** Stores one u32 little-endian. */
static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/** Stores one float32 as its exact little-endian bit pattern. */
static void put_f32(uint8_t *p, float f)
{
    uint32_t bits; /* Bit pattern of f. */

    memcpy(&bits, &f, sizeof(bits));
    put_u32(p, bits);
}

/** Builds the stock status source from the one snapshot. */
void pwr_touch_status_build(const pwr_snapshot_t *s, uint16_t meter_word, pwr_touch_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->meter_word = meter_word;
    memcpy(out->station_ip, s->station_ip, sizeof(out->station_ip)); /* Current IP; all zero while disconnected. */
    memcpy(out->meter, s->touch_meter, sizeof(out->meter));
    out->relay = s->relay ? 1u : 0u;
    out->auto_off = s->auto_off ? 1u : 0u;
    out->countdown_ctl = s->countdown_ctl;
    out->usb1 = s->usb1 ? 1u : 0u;
    out->follow = s->usb1_follow ? 1u : 0u;
    out->bed_raw = s->bed_raw;
    out->nozzle_raw = s->nozzle_raw;
    out->duration_s = s->countdown_s;
    out->left_s = s->countdown_left_s;
}

/** Writes the cmd-1 status frame. */
size_t pwr_touch_encode_status(const pwr_touch_status_t *status, uint8_t *out, size_t capacity)
{
    uint8_t pl[PWR_TOUCH_STATUS_LEN]; /* Status payload. */
    uint16_t m;                       /* Meter status word. */

    if (status == NULL || out == NULL || capacity < PWR_TOUCH_STATUS_FRAME) {
        return 0;
    }
    memset(pl, 0, sizeof(pl));
    m = status->meter_word;
    pl[0] = (uint8_t)(((m >> 8) & 6u) | ((m >> 7) & 1u));
    memcpy(pl + 1, status->station_ip, sizeof(status->station_ip));
    put_f32(pl + 20, status->meter[0]);
    put_f32(pl + 24, status->meter[1]);
    put_f32(pl + 28, status->meter[2]);
    put_f32(pl + 32, status->meter[3]);
    put_f32(pl + 36, status->meter[4]);
    pl[40] = status->relay != 0 ? 1 : 0;
    pl[41] = status->auto_off;
    pl[42] = status->countdown_ctl;
    pl[43] = status->usb1 != 0 ? 1 : 0;
    pl[44] = status->follow != 0 ? 1 : 0;
    pl[48] = status->bed_raw;
    pl[49] = status->nozzle_raw;
    put_u32(pl + 52, status->duration_s);
    put_u32(pl + 56, status->left_s);
    return pwr_touch_encode_frame(1, pl, sizeof(pl), out, capacity);
}

/** Writes one PWR message. */
size_t pwr_touch_encode_message(pwr_touch_tx_kind_t kind, uint8_t channel, const uint8_t dest[6],
                                const uint8_t *body, size_t body_n, uint8_t *out, size_t capacity)
{
    static const uint8_t unbind_body[2] = {0x5A, 0xA5}; /* Body of the local unbind message. */
    uint8_t type;           /* Envelope type. */
    uint8_t state;          /* Envelope state. */
    uint8_t flags;          /* Envelope flags byte. */
    const uint8_t *payload; /* Body to copy. */
    size_t n;               /* Body length. */
    size_t i;               /* Zero-fill index. */

    if (out == NULL || dest == NULL) {
        return 0;
    }
    payload = NULL;
    n = 0;
    flags = channel;
    switch (kind) {
    case PWR_TOUCH_TX_ADVERT:
        if (body == NULL || body_n != PWR_TOUCH_ADVERT_BODY) {
            return 0;
        }
        type = 1;
        state = 1;
        flags = PWR_TOUCH_FLAGS_PWR;
        payload = body;
        n = body_n;
        break;
    case PWR_TOUCH_TX_HELLO:
        type = 4;
        state = 4;
        break;
    case PWR_TOUCH_TX_LINKUP:
        type = 5;
        state = 5;
        break;
    case PWR_TOUCH_TX_LIST:
        type = 2;
        state = 5;
        break;
    case PWR_TOUCH_TX_KEEPALIVE:
        type = 8;
        state = 5;
        break;
    case PWR_TOUCH_TX_PROBE:
        type = 3;
        state = 5;
        flags = PWR_TOUCH_FLAGS_PWR;
        break;
    case PWR_TOUCH_TX_STATUS:
        type = 5;
        state = 5;
        payload = body;
        n = body_n;
        break;
    case PWR_TOUCH_TX_UNBIND:
        type = 4;
        state = 5;
        payload = unbind_body;
        n = sizeof(unbind_body);
        break;
    default:
        return 0;
    }
    if (n > PWR_TOUCH_MAX_BODY || capacity < PWR_TOUCH_ENV_LEN + n ||
        (kind == PWR_TOUCH_TX_STATUS && (payload == NULL || n == 0))) {
        return 0;
    }
    out[0] = type;
    out[1] = state;
    out[2] = PWR_TOUCH_MAGIC_TO_TOUCH;
    out[3] = PWR_TOUCH_CLASS_PWR;
    out[4] = flags;
    memcpy(out + 5, dest, 6);
    out[11] = (uint8_t)n;
    for (i = 0; i < n; i++) {
        out[PWR_TOUCH_ENV_LEN + i] = payload != NULL ? payload[i] : 0;
    }
    return PWR_TOUCH_ENV_LEN + n;
}

/** Serializes the version 2 peer record. */
void pwr_touch_record_encode(const pwr_touch_record_t *rec, uint8_t out[PWR_TOUCH_RECORD_LEN])
{
    size_t at = 1; /* Write position behind the version byte. */

    out[0] = TOUCH_RECORD_VERSION2;
    memcpy(out + at, rec->addr, sizeof(rec->addr));
    at += sizeof(rec->addr);
    memcpy(out + at, rec->ssid, sizeof(rec->ssid));
    at += sizeof(rec->ssid);
    memcpy(out + at, rec->password, sizeof(rec->password));
    at += sizeof(rec->password);
    memcpy(out + at, rec->opaque, sizeof(rec->opaque));
    at += sizeof(rec->opaque);
    out[at] = rec->channel;
}

/** Validates and decodes a stored peer record. */
bool pwr_touch_record_decode(const uint8_t *data, size_t n, pwr_touch_record_t *out, bool *legacy)
{
    pwr_touch_record_t rec; /* Result under construction. */

    if (data == NULL) {
        return false;
    }
    if (legacy != NULL) {
        *legacy = false;
    }
    memset(&rec, 0, sizeof(rec));
    if (n == PWR_TOUCH_RECORD_LEN && data[0] == TOUCH_RECORD_VERSION2) {
        size_t at = 1; /* Read position. */

        memcpy(rec.addr, data + at, sizeof(rec.addr));
        at += sizeof(rec.addr);
        memcpy(rec.ssid, data + at, sizeof(rec.ssid));
        at += sizeof(rec.ssid);
        memcpy(rec.password, data + at, sizeof(rec.password));
        at += sizeof(rec.password);
        memcpy(rec.opaque, data + at, sizeof(rec.opaque));
        at += sizeof(rec.opaque);
        rec.channel = data[at];
        if (!field_terminated((const uint8_t *)rec.ssid, sizeof(rec.ssid)) ||
            !field_terminated((const uint8_t *)rec.password, sizeof(rec.password))) {
            return false;
        }
    } else if (n == PWR_TOUCH_RECORD_V1_LEN && data[0] == TOUCH_RECORD_VERSION1) {
        rec.channel = data[1];
        memcpy(rec.addr, data + 2, sizeof(rec.addr));
        if (legacy != NULL) {
            *legacy = true;
        }
    } else {
        return false;
    }
    if (rec.channel < 1 || rec.channel > TOUCH_CHANNEL_MAX || !addr_unicast(rec.addr)) {
        return false;
    }
    if (out != NULL) {
        *out = rec;
    }
    return true;
}

/** Builds a record from a transport sender and a 103-byte body. */
void pwr_touch_record_from_body(pwr_touch_record_t *out, const uint8_t src[6], const uint8_t body[PWR_TOUCH_CRED_LEN])
{
    memcpy(out->addr, src, sizeof(out->addr));
    memcpy(out->ssid, body, sizeof(out->ssid));
    memcpy(out->password, body + sizeof(out->ssid), sizeof(out->password));
    memcpy(out->opaque, body + sizeof(out->ssid) + sizeof(out->password), sizeof(out->opaque));
    out->channel = body[sizeof(out->ssid) + sizeof(out->password) + sizeof(out->opaque)];
}

/** Returns the stable text of an error class. */
const char *pwr_touch_error_text(pwr_touch_error_t error)
{
    switch (error) {
    case PWR_TOUCH_ERR_TRANSPORT:
        return "Touch radio failure";
    case PWR_TOUCH_ERR_ERASE:
        return "Touch unbound; record removal pending, a reboot can restore the old peer";
    case PWR_TOUCH_ERR_PERSIST:
        return "Touch peer not saved";
    case PWR_TOUCH_ERR_CONFLICT:
        return "Touch channel differs from Wi-Fi";
    case PWR_TOUCH_ERR_LOST:
        return "Touch link lost";
    case PWR_TOUCH_ERR_NONE:
    default:
        return "";
    }
}

/** Returns the wire name of a link state. */
const char *pwr_touch_state_name(pwr_touch_state_t state)
{
    switch (state) {
    case PWR_TOUCH_BINDING:
        return "binding";
    case PWR_TOUCH_HELLO:
        return "hello";
    case PWR_TOUCH_LINKED:
        return "linked";
    case PWR_TOUCH_LOST:
        return "lost";
    case PWR_TOUCH_DISABLED:
    default:
        return "disabled";
    }
}

/* ------------------------------------------------------------------------------------------
 * State transitions
 * ---------------------------------------------------------------------------------------- */

/** Updates the published state if it changed. */
static void set_wire_state(pwr_touch_logic_t *s, pwr_touch_effects_t *out, pwr_link_state_t state)
{
    if (s->wire_state != state) {
        s->wire_state = state;
        publish(out);
    }
}

/** Refreshes link supervision for one admitted message. */
static void refresh_rx(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t at)
{
    bool was_alive = s->alive;        /* Previous alive flag. */
    bool was_lost = s->lost_reported; /* Previous three-strike flag. */
    bool had_rx = s->have_rx;         /* Previous receive baseline. */

    if (!had_rx || at > s->last_rx_us) {
        s->last_rx_us = at;
    }
    s->have_rx = true;
    s->alive = true;
    s->probe_strikes = 0;
    s->lost_reported = false;
    if (!was_alive || was_lost || !had_rx) {
        publish(out);
    }
}

/** Requests the bind hop at position idx of the ascending cyclic country list. */
static void hop_request(pwr_touch_logic_t *s, pwr_touch_effects_t *out, uint8_t idx)
{
    s->hop_index = idx;
    s->hop_channel = s->legal_count != 0 ? s->legal[idx % s->legal_count] : 0;
    s->hop_wait_ack = true;
    s->hop_ok = false;
    net_request(s, out, PWR_TOUCH_NET_BIND, s->hop_channel);
}

/** Emits one advertisement when the current hop is on the radio. */
static void advertise_hop(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us)
{
    if (!s->hop_ok || !s->bcast_ready || now_us < s->advert_due_us) {
        return;
    }
    s->advert_due_us = now_us + PWR_TOUCH_BIND_HOP_US; /* One advertisement per due tick. */
    tx_add(out, PWR_TOUCH_TX_ADVERT, k_broadcast);
}

/** Ends a sweep or hello round. Only a sweep timeout can restore the previous peer. */
static void end_round(pwr_touch_logic_t *s, pwr_touch_effects_t *out, bool restore_previous)
{
    if (s->have_peer) {
        memcpy(out->peer.remove[out->peer.remove_count++], s->peer.addr, 6);
    }
    s->generation++;
    out->peer.generation = s->generation;
    out->peer.add_broadcast = true;
    memset(s->discovery, 0xFF, sizeof(s->discovery));
    s->have_peer = restore_previous;
    s->peer_ready = false;
    s->alive = false;
    s->rec_pending = false;
    s->keepalive_sent = false;
    s->hop_wait_ack = false;
    s->hop_ok = false;
    s->bind_deadline_us = 0;
    advert_clear(s);
    if (restore_previous) {
        s->peer = s->previous;
        out->peer.add_peer = true;
        out->peer.peer = s->peer;
        /* The sweep outlasted supervision. Probe as soon as the encrypted peer is ready. */
        s->probe_due_us = 0;
        set_wire_state(s, out, PWR_LINK_LINKED);
    } else {
        memset(s->peer.addr, 0xFF, sizeof(s->peer.addr));
        set_wire_state(s, out, PWR_LINK_GAVE_UP);
    }
    s->have_previous = false;
    net_request(s, out, PWR_TOUCH_NET_RELEASE, restore_previous ? s->peer.channel : 0);
    publish(out);
}

/** Ends the current peer association and returns to state 0. */
static void drop_peer(pwr_touch_logic_t *s, pwr_touch_effects_t *out)
{
    if (s->have_peer) {
        memcpy(out->peer.remove[out->peer.remove_count++], s->peer.addr, 6);
    }
    s->generation++;
    out->peer.generation = s->generation;
    s->have_peer = false;
    s->peer_ready = false;
    s->alive = false;
    s->have_previous = false;
    s->have_saved = false;
    memset(s->peer.addr, 0xFF, sizeof(s->peer.addr));
    memset(s->discovery, 0xFF, sizeof(s->discovery));
    advert_clear(s);
    s->keepalive_sent = false;
    s->probe_strikes = 0;
    s->lost_reported = false;
    s->rec_pending = false;
    set_wire_state(s, out, PWR_LINK_IDLE);
    publish(out);
}

/** Emits the boot effects once. */
static void flush_boot(pwr_touch_logic_t *s, pwr_touch_effects_t *out)
{
    if (!s->boot_pending) {
        return;
    }
    s->boot_pending = false;
    s->generation++;
    out->peer.generation = s->generation;
    out->peer.add_broadcast = true;
    s->bcast_ready = false;
    if (s->have_peer) {
        out->peer.add_peer = true;
        out->peer.peer = s->peer;
        s->peer_ready = false;
        s->alive = true;
        s->have_rx = true;
        s->last_rx_us = s->boot_us;
        s->keepalive_sent = false;
    } else {
        s->alive = false;
    }
    publish(out);
}

/* ------------------------------------------------------------------------------------------
 * Command mapping
 * ---------------------------------------------------------------------------------------- */

/** Stores the safe diagnostic bytes of one admitted AA command. */
static void diag_command(pwr_touch_effects_t *out, const pwr_touch_command_t *c, pwr_touch_reason_t reason)
{
    out->diag.reason = reason;
    out->diag.type = 5;
    out->diag.state = 5;
    out->diag.cmd = c->cmd;
    out->diag.declared_len = c->n;
    if (c->kind != PWR_TOUCH_CMD_CREDENTIALS && c->n != 0 && c->payload != NULL) {
        out->diag.data_len = c->n < PWR_TOUCH_DIAG_DATA ? c->n : PWR_TOUCH_DIAG_DATA;
        memcpy(out->diag.data, c->payload, out->diag.data_len);
    }
}

/**
 * Maps one decoded AA command to the owner action and the stock handler result. Returns the stock handler result:
 * 0 for a valid listed handler, -1 for a handler admission failure. The owner still applies the mutation rules.
 */
static int command_action(pwr_touch_logic_t *s, pwr_touch_via_t via, const uint8_t *frame, int64_t arrival_us,
                          const pwr_touch_command_t *c, pwr_touch_effects_t *out)
{
    pwr_touch_action_t *a = &out->action; /* Action to fill. */
    int result = 0;                       /* Stock handler result. */

    s->pending.used = false; /* A new mapping replaces any key that an earlier event did not commit. */
    a->arrival_us = arrival_us;
    switch (c->kind) {
    case PWR_TOUCH_CMD_POLL:
        out->poll_status = true;
        return 0;
    case PWR_TOUCH_CMD_SET:
        if (c->n != 2) {
            return -1;
        }
        if (c->selector == PWR_TOUCH_SEL_COUNTDOWN) {
            a->kind = PWR_TOUCH_ACT_CD_CONTROL;
            a->value = c->value;
            break;
        }
        if (c->selector > PWR_TOUCH_SEL_FOLLOW) {
            result = c->value <= 1 ? 0 : -1;
            break; /* No mutation for a selector above 4. */
        }
        if (c->value > 1) {
            return -1;
        }
        a->on = c->value != 0;
        switch (c->selector) {
        case PWR_TOUCH_SEL_RELAY:
            a->kind = PWR_TOUCH_ACT_RELAY;
            break;
        case PWR_TOUCH_SEL_AUTO_OFF:
            a->kind = PWR_TOUCH_ACT_AUTO_OFF;
            break;
        case PWR_TOUCH_SEL_USB1:
            a->kind = PWR_TOUCH_ACT_USB1;
            break;
        case PWR_TOUCH_SEL_FOLLOW:
            a->kind = PWR_TOUCH_ACT_FOLLOW;
            break;
        default:
            break;
        }
        break;
    case PWR_TOUCH_CMD_LIMIT:
        if (c->n != 2 || c->selector > 1) {
            return -1;
        }
        a->kind = PWR_TOUCH_ACT_LIMIT;
        a->selector = c->selector;
        a->value = c->value;
        break;
    case PWR_TOUCH_CMD_DURATION:
        if (c->n != 4) {
            return -1;
        }
        a->kind = PWR_TOUCH_ACT_DURATION;
        a->seconds = c->seconds;
        break;
    case PWR_TOUCH_CMD_ENERGY_RESET:
        if (c->frame_len != PWR_TOUCH_FRAME_OVERHEAD) {
            return -1;
        }
        a->kind = PWR_TOUCH_ACT_ENERGY_RESET;
        break;
    case PWR_TOUCH_CMD_CREDENTIALS:
        if (c->n != PWR_TOUCH_CRED_LEN) {
            return -1;
        }
        if (pwr_touch_decode_credentials(c->payload, c->n, NULL)) {
            a->kind = PWR_TOUCH_ACT_CREDENTIALS;
            memcpy(a->record, c->payload, sizeof(a->record));
        } /* Unterminated strings have no defined bytes to apply (U2); the handler result stays 0. */
        break;
    case PWR_TOUCH_CMD_UNKNOWN:
    default:
        return -1;
    }
    if (a->kind != PWR_TOUCH_ACT_NONE) {
        uint8_t lo = frame[3 + c->n]; /* Low CRC byte of the frame key. */
        uint8_t hi = frame[4 + c->n]; /* High CRC byte of the frame key. */
        uint8_t i;                    /* Slot index. */

        for (i = 0; i < PWR_TOUCH_DEDUP_SLOTS; i++) {
            pwr_touch_recent_t *r = &s->recent[i]; /* Scanned slot. */
            int64_t dt;                            /* Age of the stored key. */

            if (!r->used || r->matched || r->via == (uint8_t)via || r->cmd != c->cmd || r->n != c->n ||
                r->crc[0] != lo || r->crc[1] != hi) {
                continue;
            }
            dt = arrival_us - r->at_us;
            if (dt < 0 || dt > PWR_TOUCH_DEDUP_US) {
                continue;
            }
            /* The same command already applied on the other transport: answer success and change nothing. */
            r->matched = true;
            a->kind = PWR_TOUCH_ACT_NONE;
            out->diag.reason = PWR_TOUCH_REASON_DUPLICATE;
            out->diag.type = 5;
            out->diag.state = 5;
            out->diag.cmd = c->cmd;
            out->diag.declared_len = c->n;
            return 0;
        }
        /* The key is stored only after the owner applies the action, so a refused copy blocks nothing. */
        s->pending = (pwr_touch_recent_t){.used = true,
                                          .matched = false,
                                          .via = (uint8_t)via,
                                          .cmd = c->cmd,
                                          .n = c->n,
                                          .crc = {lo, hi},
                                          .at_us = arrival_us};
        diag_command(out, c, PWR_TOUCH_REASON_ADMITTED);
    } else if (result == 0) {
        diag_command(out, c, PWR_TOUCH_REASON_ADMITTED);
    }
    return result;
}

/* ------------------------------------------------------------------------------------------
 * Receive matrix
 * ---------------------------------------------------------------------------------------- */

/** Stock receive classification results. */
typedef enum {
    RX_REJECT = 0,      /**< Not admitted: no state change. */
    RX_IGNORED,         /**< No stock receive case: the classifier drops the shape before the link task. */
    RX_CONNECT,         /**< 00/01: append the sender to the list, or start the hello round. */
    RX_LIST,            /**< 02/05: a peer list request. */
    RX_RECORD_FAST,     /**< 03/05: a refresh record in state 5. */
    RX_RECORD_BIND,     /**< 04/04: the credential record of the hello round. */
    RX_UNBIND,          /**< 04/05 with 5A A5. */
    RX_FRAME,           /**< 05/05: one AA command frame. */
    RX_KEEPALIVE        /**< 08/05: an empty keepalive. */
} rx_class_t;

/** Fills the identity fields of a diagnostic from the raw message. */
static void diag_identify(pwr_touch_diag_t *d, const pwr_touch_rx_t *rx)
{
    d->type = rx->length >= 2 ? rx->data[0] : 0;
    d->state = rx->length >= 2 ? rx->data[1] : 0;
    d->declared_len = rx->length;
    d->channel = rx->channel;
    d->src[0] = rx->source[4];
    d->src[1] = rx->source[5];
}

/** Applies the stock envelope and type rules and returns the message class. */
static rx_class_t admit(const pwr_touch_logic_t *s, const pwr_touch_rx_t *rx, pwr_touch_diag_t *d,
                        pwr_touch_envelope_t *env)
{
    memset(d, 0, sizeof(*d));
    diag_identify(d, rx);
    d->binding = s->wire_state == PWR_LINK_ADVERTISE;
    if (rx->length < PWR_TOUCH_ENV_LEN) {
        d->reason = PWR_TOUCH_REASON_SHORT;
        return RX_REJECT;
    }
    if (rx->length > PWR_TOUCH_MAX_MSG) {
        d->reason = PWR_TOUCH_REASON_OVERSIZE;
        return RX_REJECT;
    }
    if (!pwr_touch_decode_envelope(rx->data, rx->length, env)) {
        d->reason = PWR_TOUCH_REASON_LENGTH;
        return RX_REJECT;
    }
    if (env->magic != PWR_TOUCH_MAGIC_TO_PWR) {
        d->reason = PWR_TOUCH_REASON_IDENTITY;
        return RX_REJECT;
    }
    if (!s->have_own || !addr_eq(env->dest, s->own) || !addr_eq(rx->destination, s->own)) {
        d->reason = PWR_TOUCH_REASON_DESTINATION;
        return RX_REJECT;
    }
    if (env->state == 5 && (!s->have_peer || !addr_eq(rx->source, s->peer.addr))) {
        d->reason = PWR_TOUCH_REASON_SOURCE; /* A linked-state frame comes only from the peer. */
        return RX_REJECT;
    }
    switch (env->type) {
    case 0:
        if (env->state != 1) {
            return RX_IGNORED;
        }
        return RX_CONNECT;
    case 2:
        if (env->state != 5 || env->body_len == 0) {
            return RX_IGNORED;
        }
        if (env->body_len < PWR_TOUCH_ADVERT_BODY) {
            d->reason = PWR_TOUCH_REASON_LENGTH; /* The stock reads 77 list bytes; refuse an unavailable read. */
            return RX_REJECT;
        }
        return RX_LIST;
    case 3:
        if (env->state != 5 || env->body_len == 0) {
            return RX_IGNORED;
        }
        return RX_RECORD_FAST;
    case 4:
        if (env->state == 4) {
            if (env->body_len == 0) {
                return RX_IGNORED;
            }
            if (rx->rssi < PWR_TOUCH_RECORD_RSSI_MIN) {
                d->reason = PWR_TOUCH_REASON_SHAPE; /* The stock classifier drops a weak 04/04 record. */
                return RX_REJECT;
            }
            return RX_RECORD_BIND;
        }
        if (env->state == 5 && env->body_len == 2 && env->body[0] == 0x5A && env->body[1] == 0xA5) {
            return RX_UNBIND;
        }
        return RX_IGNORED;
    case 5:
        if (env->state != 5 || env->body_len == 0 || env->body_len > PWR_TOUCH_MAX_AA_BODY) {
            return RX_IGNORED;
        }
        return RX_FRAME;
    case 8:
        if (env->state == 5 && env->body_len == 0) {
            return RX_KEEPALIVE;
        }
        return RX_IGNORED;
    default:
        return RX_IGNORED;
    }
}

/** Handles an admitted outer message, keeping link supervision active when OTA blocks credentials. */
static void handle_rx(pwr_touch_logic_t *s, const pwr_touch_rx_t *rx, bool ota, int64_t now_us, pwr_touch_effects_t *out)
{
    pwr_touch_envelope_t env; /* Decoded envelope. */
    pwr_touch_diag_t diag;    /* Diagnostic of the admission. */
    rx_class_t kind;          /* Admission result. */
    int64_t at;               /* Arrival time, never later than now. */
    pwr_touch_command_t cmd;  /* Decoded AA command. */
    int result;               /* Stock handler result. */

    memset(&env, 0, sizeof(env));
    kind = admit(s, rx, &diag, &env);
    if (kind == RX_REJECT) {
        out->diag = diag;
        return;
    }
    if (kind == RX_IGNORED) {
        out->diag = diag;
        return; /* No stock receive case: a dropped shape never touches receive age, alive, or the miss counter. */
    }
    at = rx->arrival_us > now_us ? now_us : rx->arrival_us;
    if (kind == RX_CONNECT) {
        diag.reason = PWR_TOUCH_REASON_BIND_REPLY;
        out->diag = diag;
        if (s->wire_state == PWR_LINK_LINKED) {
            return; /* The stock connect handler acts only when the link state is not 5. */
        }
        if (env.body_len >= 1 && env.body[0] == 1) {
            advert_append(s, rx->source);
            return; /* A list append never connects. */
        }
        if (s->wire_state == PWR_LINK_HELLO && s->have_peer) {
            memcpy(out->peer.remove[out->peer.remove_count++], s->peer.addr, 6);
        }
        s->generation++;
        s->have_previous = false; /* The reply ends the sweep. Hello has its own failure path. */
        s->have_peer = true;
        memcpy(s->peer.addr, rx->source, 6);
        s->peer.channel = rx->channel;
        s->peer_ready = false;
        memcpy(s->discovery, rx->source, 6);
        s->alive = false;
        s->have_rx = false;
        s->keepalive_sent = false;
        s->probe_strikes = 0;
        s->lost_reported = false;
        s->rec_pending = false;
        s->hop_wait_ack = false;
        s->hop_ok = false;
        s->bind_deadline_us = now_us + PWR_TOUCH_HELLO_WINDOW_US;
        s->hello_due_us = now_us;
        out->peer.add_peer = true;
        out->peer.peer = s->peer;
        out->peer.generation = s->generation; /* The broadcast peer stays installed. */
        set_wire_state(s, out, PWR_LINK_HELLO);
        net_request(s, out, PWR_TOUCH_NET_RELEASE, 0);
        publish(out);
        return;
    }
    if (s->wire_state == PWR_LINK_LINKED) {
        refresh_rx(s, out, at);
    }
    out->diag = diag;
    if (ota && (kind == RX_RECORD_FAST || kind == RX_RECORD_BIND)) {
        return; /* Preserve any earlier pending record and leave the retry gate open for this one. */
    }
    switch (kind) {
    case RX_LIST:
        if (s->wire_state == PWR_LINK_LINKED && list_has(env.body, s->own)) {
            tx_add(out, PWR_TOUCH_TX_LIST, s->peer.addr);
        }
        break;
    case RX_KEEPALIVE:
        break;
    case RX_RECORD_FAST:
        if (s->wire_state != PWR_LINK_LINKED || env.body_len != PWR_TOUCH_CRED_LEN) {
            break;
        }
        if (s->have_record && now_us - s->last_record_us < PWR_TOUCH_RECORD_FAST_US) {
            break; /* The stock shared record gate. */
        }
        s->last_record_us = now_us;
        s->have_record = true;
        out->action.kind = PWR_TOUCH_ACT_RECORD;
        out->action.arrival_us = rx->arrival_us;
        memcpy(out->action.source, rx->source, 6);
        memcpy(out->action.record, env.body, PWR_TOUCH_CRED_LEN);
        diag_command(out, &(pwr_touch_command_t){.cmd = 0, .n = env.body_len}, PWR_TOUCH_REASON_ADMITTED);
        break;
    case RX_RECORD_BIND:
        if (s->wire_state != PWR_LINK_HELLO || env.body_len != PWR_TOUCH_CRED_LEN) {
            break;
        }
        if (s->have_record && now_us - s->last_record_us < PWR_TOUCH_RECORD_BIND_US) {
            break;
        }
        if (!addr_unicast(rx->source)) {
            break; /* An unusable record MAC never links, as the stock record check requires a unicast MAC. */
        }
        s->last_record_us = now_us;
        s->have_record = true;
        s->rec_pending = true;
        memcpy(s->rec_src, rx->source, 6);
        s->rec_channel = env.body[PWR_TOUCH_CRED_LEN - 1]; /* Byte 108 of the record, not the receive channel. */
        out->action.kind = PWR_TOUCH_ACT_RECORD;
        out->action.arrival_us = rx->arrival_us;
        memcpy(out->action.source, rx->source, 6);
        memcpy(out->action.record, env.body, PWR_TOUCH_CRED_LEN);
        diag_command(out, &(pwr_touch_command_t){.cmd = 0, .n = env.body_len}, PWR_TOUCH_REASON_ADMITTED);
        break;
    case RX_UNBIND:
        if (s->wire_state != PWR_LINK_LINKED) {
            break;
        }
        drop_peer(s, out);
        out->erase_record = true;
        out->peer.add_broadcast = true;
        break;
    case RX_FRAME:
        if (s->wire_state != PWR_LINK_LINKED) {
            break;
        }
        memset(&cmd, 0, sizeof(cmd));
        if (pwr_touch_decode_dispatch(env.body, env.body_len, env.body_len, false, &cmd) != 0) {
            out->diag.reason = PWR_TOUCH_REASON_UNKNOWN_CMD;
            out->diag.cmd = env.body_len >= 2 ? env.body[1] : 0;
            out->diag.declared_len = env.body_len;
            break;
        }
        result = command_action(s, PWR_TOUCH_VIA_ENOW, env.body, rx->arrival_us, &cmd, out);
        (void)result; /* The ESP-NOW dispatcher discards the handler result. */
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------------------------------
 * Events and timers
 * ---------------------------------------------------------------------------------------- */

/** Handles a network manager status. */
static void handle_net(pwr_touch_logic_t *s, const pwr_touch_net_t *net, int64_t now_us, pwr_touch_effects_t *out)
{
    bool changed = net->station_up != s->station_up || net->station_channel != s->station_channel ||
                   net->channel != s->net_channel; /* Visible fields. */
    uint8_t i; /* Legal list index. */

    s->legal_count = net->legal_count > PWR_TOUCH_MAX_CHANNELS ? PWR_TOUCH_MAX_CHANNELS : net->legal_count;
    for (i = 0; i < s->legal_count; i++) {
        s->legal[i] = net->legal[i];
    }
    s->net_status_gen = net->generation;
    s->net_ready = net->ready;
    s->net_ok = net->channel_ok;
    s->net_channel = net->channel;
    s->station_up = net->station_up;
    s->station_channel = net->station_channel;
    note_channel(s, net->channel);
    if (s->wire_state == PWR_LINK_ADVERTISE && s->hop_wait_ack && net->generation == s->net_gen) {
        if (net->ready && net->channel_ok && net->channel == s->hop_channel) {
            s->hop_wait_ack = false;
            s->hop_ok = true;
            s->advert_due_us = now_us;
            s->hop_due_us = now_us + PWR_TOUCH_BIND_HOP_US;
            advertise_hop(s, out, now_us);
        } else if (!net->channel_ok || net->ready) {
            s->hop_wait_ack = false; /* A failed hop sends nothing and waits for the next 200 ms tick. */
            s->hop_ok = false;
            s->hop_due_us = now_us + PWR_TOUCH_BIND_HOP_US;
        }
    }
    if (s->wire_state == PWR_LINK_ADVERTISE && s->legal_count != 0 && s->hop_channel == 0 && !s->hop_wait_ack) {
        hop_request(s, out, 0); /* The legal list arrived after the window opened. */
        s->hop_due_us = now_us + PWR_TOUCH_BIND_HOP_US;
    }
    if (changed) {
        publish(out);
    }
}

/** Handles a peer table completion. */
static void handle_done(pwr_touch_logic_t *s, const pwr_touch_input_t *ev, int64_t now_us, pwr_touch_effects_t *out)
{
    switch (ev->done) {
    case PWR_TOUCH_DONE_PEER_ADD:
        if (ev->generation != s->generation || !s->have_peer) {
            return;
        }
        if (!ev->ok) {
            s->transport_error = true;
            s->peer_ready = false;
            s->alive = false;
            end_round(s, out, false);
            publish(out);
            return;
        }
        s->peer_ready = true;
        s->transport_error = false;
        if (s->wire_state == PWR_LINK_HELLO) {
            tx_add(out, PWR_TOUCH_TX_HELLO, s->discovery);
            s->hello_due_us = now_us + PWR_TOUCH_HELLO_US;
        }
        publish(out);
        break;
    case PWR_TOUCH_DONE_BROADCAST_ADD:
        if (ev->generation != s->generation) {
            return;
        }
        if (ev->ok) {
            s->bcast_ready = true;
            if (s->wire_state == PWR_LINK_ADVERTISE) {
                advertise_hop(s, out, now_us);
            }
        } else {
            s->transport_error = true;
            if (s->wire_state == PWR_LINK_ADVERTISE) {
                end_round(s, out, false);
            }
        }
        break;
    case PWR_TOUCH_DONE_RECORD:
        s->persist_pending = false;
        s->persist_error = !ev->ok; /* A failed write keeps have_saved, so the snapshot reports a persist error. */
        publish(out);
        break;
    default:
        break;
    }
}

/** Opens or restarts the bind window. */
static void bind_start(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us)
{
    if (s->wire_state == PWR_LINK_HELLO) {
        return; /* Event 0 is not accepted during a hello round. */
    }
    if (s->have_peer) {
        s->previous = s->peer;
        s->have_previous = true;
        memcpy(out->peer.remove[out->peer.remove_count++], s->peer.addr, 6);
    }
    s->generation++;
    out->peer.generation = s->generation;
    out->peer.add_broadcast = true;
    s->bcast_ready = false;
    s->have_peer = false;
    s->peer_ready = false;
    s->alive = false;
    if (!s->have_previous) {
        s->have_rx = false;
    }
    s->keepalive_sent = false;
    s->probe_strikes = 0;
    s->lost_reported = false;
    s->rec_pending = false;
    memset(s->peer.addr, 0xFF, sizeof(s->peer.addr));
    memset(s->discovery, 0xFF, sizeof(s->discovery));
    advert_clear(s);
    s->bind_start_us = now_us;
    s->bind_deadline_us = now_us + PWR_TOUCH_BIND_WINDOW_US;
    s->hop_index = 0;
    s->hop_wait_ack = false;
    s->hop_ok = false;
    s->hop_channel = 0;
    s->hop_due_us = now_us + PWR_TOUCH_BIND_HOP_US;
    s->advert_due_us = now_us;
    set_wire_state(s, out, PWR_LINK_ADVERTISE);
    hop_request(s, out, 0);
    publish(out);
}

/** Local unbind: one unbind message, then the peer association is gone. */
static void local_unbind(pwr_touch_logic_t *s, pwr_touch_effects_t *out)
{
    bool had_peer = s->have_peer; /* A peer exists at entry. */
    bool had_saved = s->have_saved; /* A durable record may exist. */

    if (!had_peer && !had_saved && s->wire_state == PWR_LINK_IDLE) {
        return; /* Already unbound. */
    }
    if (had_peer && s->peer_ready) {
        tx_add(out, PWR_TOUCH_TX_UNBIND, s->peer.addr);
    }
    drop_peer(s, out);
    out->peer.add_broadcast = true;
    out->erase_record = true;
    net_request(s, out, PWR_TOUCH_NET_RELEASE, 0);
    publish(out);
}

void pwr_touch_logic_action_commit(pwr_touch_logic_t *s, bool accepted, pwr_touch_effects_t *out)
{
    if (s->pending.used) {
        if (accepted) {
            s->recent[s->recent_next] = s->pending; /* A stored key suppresses one copy on the other transport. */
            s->recent_next = (uint8_t)((s->recent_next + 1u) % PWR_TOUCH_DEDUP_SLOTS);
        }
        s->pending.used = false;
    }
    if (s->http_pending) {
        s->http_pending = false;
        if (accepted) {
            s->http_ip = s->http_pending_ip;
            s->http_ip_known = true;
            http_contact(s, s->http_pending_us, out);
        }
    }
}

/** Runs the bind and hello timers. */
static void run_timers(pwr_touch_logic_t *s, int64_t now_us, pwr_touch_effects_t *out)
{
    if (pwr_touch_logic_http_expire(s, now_us)) {
        publish(out); /* The Touch left its HTTP presence window: reachable may fall. */
    }
    if (s->wire_state == PWR_LINK_ADVERTISE) {
        if (now_us >= s->bind_deadline_us) {
            end_round(s, out, s->have_previous);
            return;
        }
        if (!s->hop_wait_ack && now_us >= s->hop_due_us) {
            uint8_t next = 0; /* Next position. */

            if (s->legal_count != 0) {
                next = (uint8_t)((s->hop_index + 1u) % s->legal_count);
            }
            hop_request(s, out, next);
            s->hop_due_us = now_us + PWR_TOUCH_BIND_HOP_US;
        }
        advertise_hop(s, out, now_us);
        return;
    }
    if (s->wire_state == PWR_LINK_HELLO) {
        if (now_us >= s->bind_deadline_us && !s->rec_pending) {
            /* An accepted record that waits for the network (for example held during a firmware upload) keeps the
             * round: its completion sends the link-up or, on failure, lets this timeout run. */
            end_round(s, out, false);
            return;
        }
        if (s->peer_ready && now_us >= s->hello_due_us) {
            tx_add(out, PWR_TOUCH_TX_HELLO, s->discovery);
            s->hello_due_us += PWR_TOUCH_HELLO_US;
            if (s->hello_due_us <= now_us) {
                s->hello_due_us = now_us + PWR_TOUCH_HELLO_US;
            }
        }
        return;
    }
    if (s->wire_state != PWR_LINK_LINKED || !s->peer_ready) {
        return;
    }
    if (s->alive) {
        if (!s->have_rx || now_us - s->last_rx_us >= PWR_TOUCH_LOST_AFTER_US) {
            s->alive = false;
            s->probe_strikes = 0;
            s->lost_reported = false;
            s->probe_due_us = now_us;
            publish(out);
        } else if (!s->keepalive_sent || now_us - s->last_keepalive_us >= PWR_TOUCH_KEEPALIVE_US) {
            tx_add(out, PWR_TOUCH_TX_KEEPALIVE, s->peer.addr);
            s->keepalive_sent = true;
            s->last_keepalive_us = now_us;
        }
    }
    if (!s->alive && now_us >= s->probe_due_us) {
        tx_add(out, PWR_TOUCH_TX_PROBE, s->peer.addr);
        if (s->probe_strikes < PWR_TOUCH_PROBE_STRIKES) {
            s->probe_strikes++;
        }
        if (s->probe_strikes >= PWR_TOUCH_PROBE_STRIKES && !s->lost_reported) {
            s->lost_reported = true;
            publish(out);
        }
        s->probe_due_us = now_us + PWR_TOUCH_PROBE_US;
    }
}

/** Records one HTTP contact from the learned Touch address: the presence time and its publish transitions. */
static void http_contact(pwr_touch_logic_t *s, int64_t at_us, pwr_touch_effects_t *out)
{
    bool first = !s->have_http;     /* No earlier contact since boot. */
    bool was_present = s->http_present; /* Presence before this contact. */

    if (!s->have_http || at_us > s->http_last_us) {
        s->http_last_us = at_us > 0 ? at_us : 0;
    }
    s->have_http = true;
    s->http_present = true;
    if (first || !was_present) {
        publish(out);
    }
}

/** Handles one raw HTTP AA frame. It changes no link state and sends nothing. */
void pwr_touch_logic_http_frame(pwr_touch_logic_t *s, const uint8_t *frame, size_t available, uint8_t frame_len,
                                uint32_t client_ip, int64_t arrival_us, pwr_touch_effects_t *out)
{
    pwr_touch_command_t cmd;  /* Decoded AA command. */
    pwr_touch_reason_t why;   /* AA validation result. */
    int result;               /* Stock handler result. */

    fx_clear(out);
    s->http_pending = false; /* A refused or malformed frame must not replace the learned address. */
    if (!aa_validate(frame, available, frame_len, &why)) {
        out->diag.reason = why;
        out->diag.type = 5;
        out->diag.state = 5;
        out->diag.cmd = frame != NULL && available >= 2 ? frame[1] : 0;
        out->diag.declared_len = (uint16_t)available;
        out->handler_result = -1;
        out->handler_result_valid = true;
        return;
    }
    result = pwr_touch_decode_dispatch(frame, available, frame_len, true, &cmd);
    if (result != 0) {
        out->diag.reason = PWR_TOUCH_REASON_UNKNOWN_CMD;
        out->diag.type = 5;
        out->diag.state = 5;
        out->diag.cmd = frame[1];
        out->diag.declared_len = (uint16_t)available;
        out->handler_result = -1;
        out->handler_result_valid = true;
    } else {
        out->handler_result = command_action(s, PWR_TOUCH_VIA_HTTP, frame, arrival_us, &cmd, out);
        out->handler_result_valid = true;
    }
    if (out->handler_result == 0 && client_ip != 0) {
        /* The address is learned, and the frame counts as a contact, only after the owner accepts the action. */
        s->http_pending = true;
        s->http_pending_ip = client_ip;
        s->http_pending_us = arrival_us;
    }
}

/* ------------------------------------------------------------------------------------------
 * Public state machine
 * ---------------------------------------------------------------------------------------- */

void pwr_touch_logic_init(pwr_touch_logic_t *s, const pwr_touch_peer_t *stored_or_null, int64_t now_us)
{
    memset(s, 0, sizeof(*s));
    s->generation = 1;
    s->boot_us = now_us;
    s->boot_pending = true;
    memset(s->discovery, 0xFF, sizeof(s->discovery));
    memset(s->peer.addr, 0xFF, sizeof(s->peer.addr));
    advert_clear(s);
    if (stored_or_null != NULL) {
        s->wire_state = PWR_LINK_LINKED;
        s->have_peer = true;
        s->peer = *stored_or_null;
        s->have_saved = true;
        s->alive = true;
        s->have_rx = true;
        s->last_rx_us = now_us;
        s->channel = stored_or_null->channel;
        s->keepalive_sent = false;
    } else {
        s->wire_state = PWR_LINK_IDLE;
    }
}

void pwr_touch_logic_set_own(pwr_touch_logic_t *s, const uint8_t addr[6])
{
    memcpy(s->own, addr, 6);
    s->have_own = true;
}

void pwr_touch_logic_event(pwr_touch_logic_t *s, const pwr_touch_input_t *event, int64_t now_us,
                           pwr_touch_effects_t *out)
{
    fx_clear(out);
    if (event->kind == PWR_TOUCH_EV_HTTP_CONTACT) {
        if (!s->http_ip_known || event->contact_ip != s->http_ip) {
            return; /* Another HTTP client (a browser, a script) or an unlearned address is not the Touch. */
        }
        http_contact(s, event->contact_us, out);
        return;
    }
    flush_boot(s, out);
    switch (event->kind) {
    case PWR_TOUCH_EV_RX:
        handle_rx(s, &event->rx, event->ota, now_us, out);
        break;
    case PWR_TOUCH_EV_NET:
        handle_net(s, &event->net, now_us, out);
        break;
    case PWR_TOUCH_EV_BIND_START:
        bind_start(s, out, now_us);
        break;
    case PWR_TOUCH_EV_UNBIND:
        local_unbind(s, out);
        break;
    case PWR_TOUCH_EV_DONE:
        handle_done(s, event, now_us, out);
        break;
    default:
        break;
    }
    run_timers(s, now_us, out);
}

void pwr_touch_logic_tick(pwr_touch_logic_t *s, int64_t now_us, pwr_touch_effects_t *out)
{
    fx_clear(out);
    flush_boot(s, out);
    run_timers(s, now_us, out);
}

int64_t pwr_touch_logic_http_deadline(const pwr_touch_logic_t *s)
{
    return s->http_present ? s->http_last_us + PWR_TOUCH_HTTP_PRESENT_US : INT64_MAX;
}

bool pwr_touch_logic_http_expire(pwr_touch_logic_t *s, int64_t now_us)
{
    if (!s->http_present || now_us < pwr_touch_logic_http_deadline(s)) {
        return false;
    }
    s->http_present = false;
    return true;
}

int64_t pwr_touch_logic_deadline(const pwr_touch_logic_t *s)
{
    int64_t t = INT64_MAX; /* Earliest due time so far. */

    if (s->boot_pending) {
        t = s->boot_us;
    }
    switch (s->wire_state) {
    case PWR_LINK_ADVERTISE:
        if (s->bind_deadline_us < t) {
            t = s->bind_deadline_us;
        }
        if (!s->hop_wait_ack && s->hop_due_us < t) {
            t = s->hop_due_us; /* An unacknowledged hop waits for the manager, not the clock. */
        }
        if (s->hop_ok && s->bcast_ready && s->advert_due_us < t) {
            t = s->advert_due_us;
        }
        break;
    case PWR_LINK_HELLO:
        if (!s->rec_pending && s->bind_deadline_us < t) {
            t = s->bind_deadline_us; /* No give-up deadline while a record waits for the network. */
        }
        if (s->peer_ready && s->hello_due_us < t) {
            t = s->hello_due_us;
        }
        break;
    case PWR_LINK_LINKED:
        if (s->alive) {
            if (s->have_rx && s->last_rx_us + PWR_TOUCH_LOST_AFTER_US < t) {
                t = s->last_rx_us + PWR_TOUCH_LOST_AFTER_US;
            }
            if (!s->keepalive_sent) {
                t = 0; /* The first keepalive of a restored or new link is due immediately. */
            } else if (s->last_keepalive_us + PWR_TOUCH_KEEPALIVE_US < t) {
                t = s->last_keepalive_us + PWR_TOUCH_KEEPALIVE_US;
            }
        } else if (s->probe_due_us < t) {
            t = s->probe_due_us;
        }
        break;
    default:
        break;
    }
    if (pwr_touch_logic_http_deadline(s) < t) {
        t = pwr_touch_logic_http_deadline(s); /* The presence end changes reachable, so the owner must wake for it. */
    }
    return t;
}

void pwr_touch_logic_snapshot(const pwr_touch_logic_t *s, int64_t now_us, pwr_touch_snapshot_t *out)
{
    int64_t age; /* Age in microseconds. */

    memset(out, 0, sizeof(*out));
    switch (s->wire_state) {
    case PWR_LINK_ADVERTISE:
        out->state = PWR_TOUCH_BINDING;
        break;
    case PWR_LINK_HELLO:
        out->state = PWR_TOUCH_HELLO;
        break;
    case PWR_LINK_LINKED:
        out->state = s->alive ? PWR_TOUCH_LINKED : PWR_TOUCH_LOST; /* LOST is linked and not alive. */
        break;
    default:
        out->state = PWR_TOUCH_DISABLED;
        break;
    }
    out->have_peer = s->have_peer || s->have_previous;
    if (s->have_previous) {
        memcpy(out->peer, s->previous.addr, 6);
        out->channel = s->previous.channel;
    } else if (s->have_peer) {
        memcpy(out->peer, s->peer.addr, 6);
        out->channel = s->channel != 0 ? s->channel : s->peer.channel;
    }
    out->reachable = s->wire_state == PWR_LINK_LINKED && s->alive;
    if (s->have_rx) {
        age = now_us - s->last_rx_us;
        if (age < 0) {
            age = 0;
        }
        out->have_rx = true;
        out->last_rx_age_ds = (uint32_t)((age + 50000) / 100000);
    }
    if (s->have_http) {
        age = now_us - s->http_last_us;
        if (age < 0) {
            age = 0;
        }
        out->have_http = true;
        out->http_age_ds = (uint32_t)((age + 50000) / 100000);
        if (age < PWR_TOUCH_HTTP_PRESENT_US) {
            out->reachable = true; /* The Touch works over its HTTP fallback while ESP-NOW is lost. */
        }
    }
    out->wifi_channel = s->station_up ? s->station_channel : 0;
    out->channel_conflict = s->have_peer && s->station_up && s->station_channel != 0 && s->peer.channel != 0 &&
                            s->station_channel != s->peer.channel &&
                            (s->wire_state == PWR_LINK_LINKED || s->wire_state == PWR_LINK_HELLO);
    out->persist_ok = !s->persist_pending && !s->persist_error;
    if (s->transport_error) {
        out->error = PWR_TOUCH_ERR_TRANSPORT;
    } else if (s->persist_error || s->persist_pending) {
        out->error = s->have_saved ? PWR_TOUCH_ERR_PERSIST : PWR_TOUCH_ERR_ERASE;
    } else if (s->wire_state == PWR_LINK_LINKED && !s->alive && !out->reachable) {
        out->error = PWR_TOUCH_ERR_LOST; /* Lost only when no transport reaches the Touch. */
    } else if (out->channel_conflict && !out->reachable) {
        out->error = PWR_TOUCH_ERR_CONFLICT;
    }
}

void pwr_touch_logic_record_applied(pwr_touch_logic_t *s, bool accepted, int64_t now_us, pwr_touch_effects_t *out)
{
    fx_clear(out);
    if (!s->rec_pending) {
        return;
    }
    s->rec_pending = false;
    if (!accepted) {
        publish(out); /* State 4 stays active until its own 20 s timeout, which may already be due. */
        return;
    }
    tx_add(out, PWR_TOUCH_TX_LINKUP, s->rec_src);
    s->have_peer = true;
    memcpy(s->peer.addr, s->rec_src, 6);
    s->peer.channel = s->rec_channel;
    s->peer_ready = true;
    memset(s->discovery, 0xFF, sizeof(s->discovery));
    s->alive = true;
    s->have_rx = true;
    s->last_rx_us = now_us;
    s->keepalive_sent = false;
    s->probe_strikes = 0;
    s->lost_reported = false;
    s->bind_deadline_us = 0;
    s->have_saved = true;
    s->persist_pending = true;
    s->persist_error = false;
    s->generation++;
    set_wire_state(s, out, PWR_LINK_LINKED);
    publish(out);
}

void pwr_touch_logic_alive_lost(pwr_touch_logic_t *s, int64_t now_us, pwr_touch_effects_t *out)
{
    fx_clear(out);
    if (s->wire_state != PWR_LINK_LINKED || !s->alive) {
        return;
    }
    s->alive = false;
    s->probe_strikes = 0;
    s->lost_reported = false;
    s->probe_due_us = now_us;
    publish(out);
}
