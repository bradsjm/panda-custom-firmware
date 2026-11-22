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

/** Longest countdown duration in seconds. */
#define TOUCH_DURATION_MAX_S 86400u
/** Highest legal channel number. */
#define TOUCH_CHANNEL_MAX 14
/** Version byte of the peer record. */
#define TOUCH_RECORD_VERSION 1
/** Bind phase: waiting for the legal channel list. */
#define PHASE_WAIT_LEGAL 0
/** Bind phase: the channel request waits for the manager acknowledgement. */
#define PHASE_WAIT_ACK 1
/** Bind phase: dwelling on an acknowledged channel. */
#define PHASE_DWELL 2
/** Bind phase: a channel set failed and the next attempt waits. */
#define PHASE_RETRY 3
/** Bind phase: the station stays on its channel and the window only advertises. */
#define PHASE_KEEP 4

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

/** Decodes and checks the envelope length rules. */
bool pwr_touch_decode_envelope(const uint8_t *data, size_t n, pwr_touch_envelope_t *out)
{
    if (data == NULL || out == NULL || n < PWR_TOUCH_ENV_LEN || n > PWR_TOUCH_MAX_MSG) {
        return false;
    }
    if ((size_t)data[11] != n - PWR_TOUCH_ENV_LEN) {
        return false;
    }
    out->type = data[0];
    out->state = data[1];
    out->magic = data[2];
    out->sender_class = data[3];
    out->flags = data[4];
    memcpy(out->dest, data + 5, 6);
    out->body_len = data[11];
    out->body = data[11] != 0 ? data + PWR_TOUCH_ENV_LEN : NULL;
    return true;
}

/** Returns true when a record string field holds a NUL within its bounds. */
static bool field_terminated(const uint8_t *field, size_t cap)
{
    return memchr(field, 0, cap) != NULL;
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

/** Parses an AA frame and reports the first failing rule. */
static bool parse_frame(const uint8_t *data, size_t n, pwr_touch_command_t *out, pwr_touch_reason_t *why)
{
    pwr_touch_command_t c;    /* Result under construction. */
    size_t len;               /* Declared payload length. */
    uint16_t crc;             /* Computed CRC. */
    pwr_touch_reason_t dummy; /* Sink when the caller wants no reason. */

    if (why == NULL) {
        why = &dummy;
    }
    *why = PWR_TOUCH_REASON_FRAME;
    if (data == NULL || n < PWR_TOUCH_FRAME_OVERHEAD || data[0] != 0xAA) {
        return false;
    }
    len = data[2];
    if (n != len + PWR_TOUCH_FRAME_OVERHEAD) {
        return false;
    }
    if (data[5 + len] != 0x5A || data[6 + len] != 0xA5) {
        return false;
    }
    crc = pwr_touch_crc16(data + 1, len + 2);
    if (data[3 + len] != (uint8_t)(crc & 0xFFu) || data[4 + len] != (uint8_t)(crc >> 8)) {
        *why = PWR_TOUCH_REASON_CRC;
        return false;
    }
    memset(&c, 0, sizeof(c));
    c.cmd = data[1];
    c.n = (uint8_t)len;
    c.payload = len != 0 ? data + 3 : NULL;
    *why = PWR_TOUCH_REASON_PAYLOAD;
    switch (c.cmd) {
    case 1:
        if (len != 0) {
            return false;
        }
        c.kind = PWR_TOUCH_CMD_POLL;
        break;
    case 2:
        if (len != 2 || data[3] > PWR_TOUCH_SEL_FOLLOW) {
            return false;
        }
        if (data[3] != PWR_TOUCH_SEL_COUNTDOWN && data[4] > 1) {
            return false;
        }
        c.kind = PWR_TOUCH_CMD_SET;
        c.selector = data[3];
        c.value = data[4];
        break;
    case 3:
        if (len != 2 || data[3] > 1) {
            return false;
        }
        c.selector = data[3];
        c.value = data[4];
        c.degrees_c = (uint8_t)(data[4] >> 1);
        c.kind = PWR_TOUCH_CMD_LIMIT; /* Bit 0 is the per-channel switch of the Touch; the raw value keeps it for the echo. */
        break;
    case 4:
        if (len != 4) {
            return false;
        }
        c.seconds = (uint32_t)data[3] | ((uint32_t)data[4] << 8) | ((uint32_t)data[5] << 16) |
                    ((uint32_t)data[6] << 24);
        if (c.seconds < 1 || c.seconds > TOUCH_DURATION_MAX_S) {
            return false;
        }
        c.kind = PWR_TOUCH_CMD_DURATION;
        break;
    case 5:
        if (len != 0) {
            return false;
        }
        c.kind = PWR_TOUCH_CMD_ENERGY_RESET;
        break;
    case 8:
        if (!pwr_touch_decode_credentials(data + 3, len, NULL)) {
            *why = len == PWR_TOUCH_CRED_LEN ? PWR_TOUCH_REASON_CREDENTIALS : PWR_TOUCH_REASON_PAYLOAD;
            return false;
        }
        c.kind = PWR_TOUCH_CMD_CREDENTIALS;
        break;
    default:
        if (c.cmd > 8) {
            *why = PWR_TOUCH_REASON_UNKNOWN_CMD; /* The stock parser has no command above 8: the frame is rejected. */
            return false;
        }
        c.kind = PWR_TOUCH_CMD_UNKNOWN;
        break;
    }
    *why = PWR_TOUCH_REASON_NONE;
    if (out != NULL) {
        *out = c;
    }
    return true;
}

/** Decodes an AA frame. */
bool pwr_touch_decode_frame(const uint8_t *data, size_t n, pwr_touch_command_t *out)
{
    return parse_frame(data, n, out, NULL);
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

/** Returns true when v is a finite number. */
static bool finite_d(double v)
{
    return v == v && v - v == 0.0;
}

/** Stores one float32 little-endian; an unavailable or non-finite value becomes zero. */
static void put_f32(uint8_t *p, double v, bool ok)
{
    float f = 0.0f; /* Value to encode. */
    uint32_t bits;  /* Bit pattern of f. */

    if (ok && finite_d(v)) {
        f = (float)v;
        if (!finite_d((double)f) || f == 0.0f) {
            f = 0.0f; /* Overflow and negative zero both encode as +0. */
        }
    }
    memcpy(&bits, &f, sizeof(bits));
    p[0] = (uint8_t)(bits & 0xFFu);
    p[1] = (uint8_t)((bits >> 8) & 0xFFu);
    p[2] = (uint8_t)((bits >> 16) & 0xFFu);
    p[3] = (uint8_t)((bits >> 24) & 0xFFu);
}

/** Stores one u32 little-endian. */
static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/** Writes the cmd-1 status frame. */
size_t pwr_touch_encode_status(const pwr_snapshot_t *power, const pwr_settings_t *settings, uint8_t bed_raw,
                               uint8_t nozzle_raw, const char *station_ip, uint8_t *out, size_t capacity)
{
    uint8_t pl[PWR_TOUCH_STATUS_LEN]; /* Status payload. */
    uint32_t left;                    /* Countdown time left in seconds, or the duration while idle (stock reload). */
    size_t ip_len = 0;                /* Length of the station IP text. */

    if (power == NULL || settings == NULL || out == NULL || capacity < PWR_TOUCH_STATUS_FRAME) {
        return 0;
    }
    memset(pl, 0, sizeof(pl));
    pl[0] = power->relay ? 1 : 0;
    if (station_ip != NULL) {
        while (ip_len < 16 && station_ip[ip_len] != '\0') {
            ip_len++;
        }
    }
    if (station_ip == NULL || ip_len == 0 || ip_len > 15) {
        station_ip = "0.0.0.0"; /* Down, unknown, or an unbounded string. */
        ip_len = 7;
    }
    memcpy(pl + 1, station_ip, ip_len); /* The tail of the 16-byte field stays zero. */
    put_f32(pl + 20, power->voltage_v, power->voltage_ok);
    put_f32(pl + 24, power->current_a, power->current_ok);
    put_f32(pl + 28, power->power_w, power->power_ok);
    put_f32(pl + 32, power->energy_kwh, power->energy_kwh_valid && power->energy_counting);
    put_f32(pl + 36, power->frequency_hz, power->frequency_ok);
    pl[40] = power->relay ? 1 : 0;
    pl[41] = power->auto_off ? 1 : 0;
    /* Countdown control byte as the stock firmware reports it: 1 running, 3 paused, 0 idle. The Touch repeats its
     * countdown start while this byte does not show a running countdown (observed on the owner's Touch). */
    pl[42] = power->countdown == PWR_CD_RUNNING ? 1 : power->countdown == PWR_CD_PAUSED ? 3 : 0;
    pl[43] = power->usb1 ? 1 : 0;
    pl[44] = power->usb1_follow ? 1 : 0;
    pl[48] = bed_raw;    /* The cmd 3 bytes as received, with the switch bit, so the Touch reads its own setting back. */
    pl[49] = nozzle_raw;
    put_u32(pl + 52, settings->countdown_s);
    left = power->countdown != PWR_CD_IDLE && power->countdown_left_valid ? power->countdown_left_s
                                                                          : settings->countdown_s;
    put_u32(pl + 56, left);
    return pwr_touch_encode_frame(1, pl, sizeof(pl), out, capacity);
}

/** Writes one PWR message. */
size_t pwr_touch_encode_message(pwr_touch_tx_kind_t kind, const uint8_t dest[6], const uint8_t *body,
                                size_t body_n, uint8_t *out, size_t capacity)
{
    static const uint8_t unbind_body[2] = {0x5A, 0xA5}; /* Body of the unbind message. */
    uint8_t type;           /* Envelope type. */
    uint8_t state;          /* Envelope state. */
    const uint8_t *payload; /* Body to copy. */
    size_t n;               /* Body length. */

    if (out == NULL || dest == NULL) {
        return 0;
    }
    payload = NULL;
    n = 0;
    switch (kind) {
    case PWR_TOUCH_TX_ADVERT:
        type = 1;
        state = 1;
        n = PWR_TOUCH_ADVERT_BODY; /* 77 zero bytes. */
        break;
    case PWR_TOUCH_TX_HELLO:
        type = 4;
        state = 4;
        break;
    case PWR_TOUCH_TX_LINKUP:
        type = 5;
        state = 5;
        break;
    case PWR_TOUCH_TX_KEEPALIVE:
        type = 8;
        state = 5;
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
    if (n > PWR_TOUCH_MAX_BODY || capacity < PWR_TOUCH_ENV_LEN + n || (kind == PWR_TOUCH_TX_STATUS && (payload == NULL || n == 0))) {
        return 0;
    }
    out[0] = type;
    out[1] = state;
    out[2] = PWR_TOUCH_MAGIC_TO_TOUCH;
    out[3] = PWR_TOUCH_CLASS_PWR;
    out[4] = PWR_TOUCH_FLAGS_PWR;
    memcpy(out + 5, dest, 6);
    out[11] = (uint8_t)n;
    if (payload != NULL) {
        memcpy(out + PWR_TOUCH_ENV_LEN, payload, n);
    } else if (n != 0) {
        memset(out + PWR_TOUCH_ENV_LEN, 0, n);
    }
    return PWR_TOUCH_ENV_LEN + n;
}

/** Returns true when an address can be a unicast station: nonzero and the multicast bit clear. */
static bool addr_unicast(const uint8_t *a)
{
    static const uint8_t zero[6] = {0, 0, 0, 0, 0, 0}; /* All-zero address. */

    return memcmp(a, zero, 6) != 0 && (a[0] & 1u) == 0;
}

/** Serializes the peer record. */
void pwr_touch_record_encode(const pwr_touch_peer_t *peer, uint8_t out[PWR_TOUCH_RECORD_LEN])
{
    out[0] = TOUCH_RECORD_VERSION;
    out[1] = peer->channel;
    memcpy(out + 2, peer->addr, 6);
}

/** Validates and decodes the peer record. */
bool pwr_touch_record_decode(const uint8_t *data, size_t n, pwr_touch_peer_t *out)
{
    if (data == NULL || n != PWR_TOUCH_RECORD_LEN || data[0] != TOUCH_RECORD_VERSION) {
        return false;
    }
    if (data[1] < 1 || data[1] > TOUCH_CHANNEL_MAX || !addr_unicast(data + 2)) {
        return false;
    }
    if (out != NULL) {
        out->channel = data[1];
        memcpy(out->addr, data + 2, 6);
    }
    return true;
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
 * Effect helpers
 * ---------------------------------------------------------------------------------------- */

/** Clears an effects record. */
static void fx_clear(pwr_touch_effects_t *out)
{
    memset(out, 0, sizeof(*out));
}

/** Appends a transmission while a slot is free. */
static void tx_add(pwr_touch_effects_t *out, pwr_touch_tx_kind_t kind, const uint8_t *dest)
{
    pwr_touch_tx_t *t; /* Slot to fill. */

    if (out->tx_count >= 3) {
        return;
    }
    t = &out->tx[out->tx_count++];
    t->kind = kind;
    memcpy(t->dest, dest, 6);
}

/** Returns true when two addresses are equal. */
static bool addr_eq(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, 6) == 0;
}

/** Issues one network manager request with a fresh generation. */
static void net_request(pwr_touch_logic_t *s, pwr_touch_effects_t *out, pwr_touch_net_mode_t mode, uint8_t channel,
                        bool reconcile)
{
    s->net_gen++;
    out->net_valid = true;
    out->net.generation = s->net_gen;
    out->net.mode = mode;
    out->net.channel = channel;
    out->net.prefer_touch = s->prefer_touch;
    out->net.reconcile_ap = reconcile;
}

/** Returns true when the Touch counts as reachable: the link is up, or an HTTP contact is inside the presence window. */
static bool reachable_at(const pwr_touch_logic_t *s, int64_t now_us)
{
    return s->state == PWR_TOUCH_LINKED ||
           (s->have_http && now_us - s->http_last_us < PWR_TOUCH_HTTP_PRESENT_US);
}

/** Reports touch_lost when it differs from the last report. */
static void update_pause(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us)
{
    bool lost = !reachable_at(s, now_us); /* The Touch is unreachable over both channels. */

    if (lost != s->reported_lost) {
        s->reported_lost = lost;
        out->pause_update = true;
        out->touch_lost = lost;
    }
}

/** Changes the link state, publishes, and updates the pause reason. */
static void set_state(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us, pwr_touch_state_t state)
{
    if (s->state != state) {
        s->state = state;
        out->publish = true;
    }
    update_pause(s, out, now_us);
}

/** Starts a hello round: sends 04/04 now and arms the 1 s link-up fallback and the 5 s retry. */
static void start_hello(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us)
{
    tx_add(out, PWR_TOUCH_TX_HELLO, s->peer.addr);
    s->hello_us = now_us;
    s->linkup_sent = false;
}

/** Sends link-up and the first keepalive. */
static void send_linkup(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us)
{
    tx_add(out, PWR_TOUCH_TX_LINKUP, s->peer.addr);
    tx_add(out, PWR_TOUCH_TX_KEEPALIVE, s->peer.addr);
    s->linkup_sent = true;
    s->have_ka = true;
    s->ka_us = now_us;
}

/** Records a new record operation and asks the adapter to run it. */
static void record_issue(pwr_touch_logic_t *s, pwr_touch_effects_t *out, pwr_touch_rec_kind_t kind,
                         const pwr_touch_peer_t *peer)
{
    s->rec_gen++;
    s->rec_kind = kind;
    if (peer != NULL) {
        s->rec_peer = *peer;
    }
    s->rec_inflight = true;
    s->rec_retry_us = 0;
    out->record.kind = kind;
    out->record.generation = s->rec_gen;
    if (peer != NULL) {
        out->record.peer = *peer;
    }
    out->publish = true;
}

/** Emits the boot effects once. */
static void flush_boot(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us)
{
    if (!s->boot_pending) {
        return;
    }
    s->boot_pending = false;
    if (s->have_peer) {
        out->peer.add_peer = true;
        out->peer.peer = s->peer;
        out->peer.generation = s->generation;
        net_request(s, out, PWR_TOUCH_NET_BOUND, s->peer.channel, false);
        out->publish = true;
        update_pause(s, out, now_us);
    }
}

/* ------------------------------------------------------------------------------------------
 * Binding
 * ---------------------------------------------------------------------------------------- */

/**
 * Returns the channel at position k of the dwell order: 1, 6, and 11 first (those that are legal), then the other legal
 * channels in ascending order. k must be below the legal count.
 */
static uint8_t bind_order_channel(const pwr_touch_logic_t *s, uint8_t k)
{
    static const uint8_t first[3] = {1, 6, 11}; /* Channels that carry most access points. */
    uint8_t order[PWR_TOUCH_MAX_CHANNELS];      /* The dwell order. */
    uint8_t n = 0;                              /* Entries in order. */
    uint8_t i, j;                               /* Loop indexes. */
    bool listed;                                /* The channel is one of the first three. */
    bool legal;                                 /* The channel is legal. */

    for (i = 0; i < 3; i++) {
        legal = false;
        for (j = 0; j < s->net.legal_count && j < PWR_TOUCH_MAX_CHANNELS; j++) {
            legal = legal || s->net.legal[j] == first[i];
        }
        if (legal && n < PWR_TOUCH_MAX_CHANNELS) {
            order[n++] = first[i];
        }
    }
    for (j = 0; j < s->net.legal_count && j < PWR_TOUCH_MAX_CHANNELS; j++) {
        listed = s->net.legal[j] == 1 || s->net.legal[j] == 6 || s->net.legal[j] == 11;
        if (!listed && n < PWR_TOUCH_MAX_CHANNELS) {
            order[n++] = s->net.legal[j];
        }
    }
    return k < n ? order[k] : (n > 0 ? order[0] : 0);
}

/** Requests the dwell at position idx of the dwell order. */
static void dwell_request(pwr_touch_logic_t *s, pwr_touch_effects_t *out, uint8_t idx)
{
    s->dwell_idx = idx;
    s->dwell_ch = bind_order_channel(s, idx);
    s->bind_phase = PHASE_WAIT_ACK;
    s->adv_on = false;
    net_request(s, out, PWR_TOUCH_NET_BIND, s->dwell_ch, false);
}

/** Moves to the next legal channel, or asks for the list when it is still unknown. */
static void dwell_next(pwr_touch_logic_t *s, pwr_touch_effects_t *out)
{
    uint8_t idx; /* Next index. */

    if (s->net.legal_count == 0) {
        s->bind_phase = PHASE_WAIT_LEGAL;
        net_request(s, out, PWR_TOUCH_NET_BIND, 0, false);
        return;
    }
    idx = (uint8_t)((s->dwell_idx + 1u) % s->net.legal_count); /* The dwell order has one entry per legal channel. */
    dwell_request(s, out, idx);
}

/** Sends the advertisement when it is armed, the broadcast peer exists, and 2 s passed since the last one. */
static void advertise(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us)
{
    static const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}; /* Broadcast address. */

    if (!s->adv_on || !s->bcast_ready || now_us < s->adv_due_us) {
        return;
    }
    s->adv_due_us = now_us + PWR_TOUCH_ADVERT_PERIOD_US; /* One advertisement per due time, however late the wake. */
    tx_add(out, PWR_TOUCH_TX_ADVERT, bcast);
}

/** Ends the bind window: restores the prior peer in HELLO, or DISABLED without one. */
static void end_bind(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us)
{
    out->peer.remove_broadcast = true;
    out->peer.generation = s->generation + 1;
    s->generation++;
    s->bcast_ready = false;
    s->adv_on = false;
    s->bind_phase = PHASE_WAIT_LEGAL;
    s->bind_deadline_us = 0;
    s->dwell_due_us = 0;
    if (s->have_peer) {
        /* The encrypted peer was removed when the window opened (a plaintext reply from its address would be dropped), so
         * install it again. Its completion starts the hello. */
        s->has_rx = false;
        s->have_ka = false;
        s->linkup_sent = false;
        s->peer_ready = false;
        out->peer.add_peer = true;
        out->peer.peer = s->peer;
        set_state(s, out, now_us, PWR_TOUCH_HELLO);
        net_request(s, out, PWR_TOUCH_NET_BOUND, s->peer.channel, true);
    } else {
        set_state(s, out, now_us, PWR_TOUCH_DISABLED);
        net_request(s, out, PWR_TOUCH_NET_RELEASE, 0, false);
    }
    out->publish = true;
}

/** Opens a bind window. A repeated start while binding changes nothing. */
static void bind_start(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us)
{
    if (s->state == PWR_TOUCH_BINDING || s->cand_pending || (s->have_peer && !s->peer_ready)) {
        return; /* Already binding, or a peer install is in flight. */
    }
    s->generation++;
    s->transport_error = false;
    s->bind_start_us = now_us;
    if (s->have_peer && s->peer_ready) {
        /* ESP-NOW drops a plaintext frame from the address of an installed encrypted peer, so the bind reply of a Touch
         * that is already paired would never arrive. The peer is installed again when the window ends without a reply. */
        memcpy(out->peer.remove[out->peer.remove_count++], s->peer.addr, 6);
        s->peer_ready = false;
    }
    s->bcast_ready = false;
    s->adv_on = false;
    s->bind_keep = s->net.station_up && s->net.station_channel != 0;
    out->peer.add_broadcast = true;
    out->peer.generation = s->generation;
    set_state(s, out, now_us, PWR_TOUCH_BINDING);
    if (s->bind_keep) {
        /* The station stays up on its channel: no stepping, and the manager gets no constraint (a release), so it
         * neither stops joins and scans nor changes the channel. The window advertises on that channel. */
        s->bind_deadline_us = now_us + PWR_TOUCH_BIND_KEEP_WINDOW_US;
        s->bind_phase = PHASE_KEEP;
        s->adv_on = true;
        s->adv_due_us = now_us;
        net_request(s, out, PWR_TOUCH_NET_RELEASE, 0, false);
    } else if (s->net.legal_count > 0) {
        s->bind_deadline_us = now_us + (int64_t)s->net.legal_count * PWR_TOUCH_DWELL_US;
        dwell_request(s, out, 0);
    } else {
        s->bind_deadline_us = now_us + (int64_t)PWR_TOUCH_MAX_CHANNELS * PWR_TOUCH_DWELL_US; /* Replaced when the list arrives. */
        s->bind_phase = PHASE_WAIT_LEGAL;
        net_request(s, out, PWR_TOUCH_NET_BIND, 0, false);
    }
    out->publish = true;
}

/** Runs the bind timers: the window end and the dwell step. */
static void bind_timers(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us)
{
    if (now_us >= s->bind_deadline_us) {
        end_bind(s, out, now_us);
        return;
    }
    if ((s->bind_phase == PHASE_DWELL || s->bind_phase == PHASE_RETRY) && now_us >= s->dwell_due_us) {
        dwell_next(s, out);
    }
    if (s->bind_phase == PHASE_DWELL || s->bind_phase == PHASE_KEEP) {
        advertise(s, out, now_us);
    }
}

/** Handles a new network status while binding. */
static void bind_net(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us)
{
    if (s->bind_phase == PHASE_WAIT_LEGAL && s->net.legal_count > 0) {
        s->bind_deadline_us = s->bind_start_us + (int64_t)s->net.legal_count * PWR_TOUCH_DWELL_US;
        dwell_request(s, out, 0);
        return;
    }
    if (s->bind_phase == PHASE_WAIT_ACK && s->net.generation == s->net_gen) {
        /* The manager publishes a failed change under the failed request generation with ready false and the error
         * set (pd_netpol_mgr_status_generation), so a terminal failure is consumed here independently of readiness. */
        if (s->net.ready && s->net.channel_ok && s->net.channel == s->dwell_ch) {
            s->bind_phase = PHASE_DWELL;
            s->dwell_due_us = now_us + PWR_TOUCH_DWELL_US;
            s->adv_on = true;
            s->adv_due_us = now_us;
            advertise(s, out, now_us);
        } else if (!s->net.channel_ok || s->net.ready) {
            s->bind_phase = PHASE_RETRY; /* Failed set, or ready on another channel: the next legal channel in 1 s. */
            s->dwell_due_us = now_us + PWR_TOUCH_DWELL_RETRY_US;
        }
    }
}

/* ------------------------------------------------------------------------------------------
 * Init, unbind
 * ---------------------------------------------------------------------------------------- */

/** Initializes the logic. */
void pwr_touch_logic_init(pwr_touch_logic_t *s, const pwr_touch_peer_t *stored_or_null, int64_t now_us)
{
    memset(s, 0, sizeof(*s));
    s->generation = 1;
    s->boot_us = now_us;
    if (stored_or_null != NULL) {
        s->state = PWR_TOUCH_HELLO;
        s->have_peer = true;
        s->peer = *stored_or_null;
        s->saved = true;
        s->boot_pending = true;
    } else {
        s->state = PWR_TOUCH_DISABLED;
    }
}

/** Sets the station address. */
void pwr_touch_logic_set_own(pwr_touch_logic_t *s, const uint8_t addr[6])
{
    memcpy(s->own, addr, 6);
    s->have_own = true;
}

/** Unbinds from any state. Idempotent. */
static void do_unbind(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us, bool send_unbind)
{
    bool nothing = s->state == PWR_TOUCH_DISABLED && !s->have_peer &&
                   (s->rec_kind == PWR_TOUCH_REC_ERASE || (s->rec_kind == PWR_TOUCH_REC_NONE && !s->saved)); /* Already unbound. */

    if (nothing) {
        return;
    }
    if (send_unbind && s->have_peer && s->peer_ready) {
        tx_add(out, PWR_TOUCH_TX_UNBIND, s->peer.addr);
    }
    if (s->state == PWR_TOUCH_BINDING) {
        out->peer.remove_broadcast = true;
    }
    if (s->have_peer) {
        memcpy(out->peer.remove[out->peer.remove_count++], s->peer.addr, 6);
        if (s->cand_pending && s->have_prev && !addr_eq(s->prev.addr, s->peer.addr)) {
            memcpy(out->peer.remove[out->peer.remove_count++], s->prev.addr, 6);
        }
    }
    s->generation++;
    out->peer.generation = s->generation;
    if (s->rec_kind != PWR_TOUCH_REC_ERASE && (s->have_peer || s->saved || s->rec_kind != PWR_TOUCH_REC_NONE)) {
        record_issue(s, out, PWR_TOUCH_REC_ERASE, NULL);
    }
    s->have_peer = false;
    s->peer_ready = false;
    s->cand_pending = false;
    s->have_prev = false;
    s->has_rx = false;
    s->have_ka = false;
    s->linkup_sent = false;
    s->bcast_ready = false;
    s->adv_on = false;
    s->bind_phase = PHASE_WAIT_LEGAL;
    s->bind_deadline_us = 0;
    s->dwell_due_us = 0;
    s->transport_error = false;
    set_state(s, out, now_us, PWR_TOUCH_DISABLED);
    net_request(s, out, PWR_TOUCH_NET_RELEASE, 0, false);
    out->publish = true;
}

/* ------------------------------------------------------------------------------------------
 * Admission
 * ---------------------------------------------------------------------------------------- */

/** Admitted message classes. */
typedef enum {
    ADM_REJECT = 0, /**< Rejected. */
    ADM_BIND_REPLY, /**< Bind reply of a candidate. */
    ADM_KEEPALIVE,  /**< Empty 08/05. */
    ADM_CRED,       /**< Raw credential record. */
    ADM_UNBIND,     /**< Unbind message. */
    ADM_FRAME       /**< AA frame. */
} adm_t;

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

/** Applies the admission rules to one message and returns its class. */
static adm_t admit(const pwr_touch_logic_t *s, const pwr_touch_rx_t *rx, pwr_touch_command_t *cmd,
                   pwr_touch_diag_t *d)
{
    static const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}; /* Broadcast address. */
    pwr_touch_envelope_t env;   /* Decoded envelope. */
    pwr_touch_reason_t why;     /* Frame rejection reason. */
    bool legal = false;         /* The receive channel is a legal channel. */
    uint8_t i;                  /* Channel index. */

    memset(d, 0, sizeof(*d));
    diag_identify(d, rx);
    d->binding = s->state == PWR_TOUCH_BINDING;
    if (rx->length < PWR_TOUCH_ENV_LEN) {
        d->reason = PWR_TOUCH_REASON_SHORT;
        return ADM_REJECT;
    }
    if (rx->length > PWR_TOUCH_MAX_MSG) {
        d->reason = PWR_TOUCH_REASON_OVERSIZE;
        return ADM_REJECT;
    }
    if (!pwr_touch_decode_envelope(rx->data, rx->length, &env)) {
        d->reason = PWR_TOUCH_REASON_LENGTH;
        return ADM_REJECT;
    }
    if (env.magic != PWR_TOUCH_MAGIC_TO_PWR || env.sender_class != PWR_TOUCH_CLASS_TOUCH ||
        env.flags != PWR_TOUCH_FLAGS_TOUCH) {
        d->reason = PWR_TOUCH_REASON_IDENTITY;
        return ADM_REJECT;
    }
    if (!s->have_own || !addr_eq(env.dest, s->own)) {
        d->reason = PWR_TOUCH_REASON_DESTINATION;
        return ADM_REJECT;
    }
    if (s->state == PWR_TOUCH_BINDING) {
        if (env.type != 0 || env.state != 1 || env.body_len != 0) {
            d->reason = PWR_TOUCH_REASON_SHAPE;
            return ADM_REJECT;
        }
        if (!addr_unicast(rx->source) || (!addr_eq(rx->destination, s->own) && !addr_eq(rx->destination, bcast))) {
            d->reason = PWR_TOUCH_REASON_SOURCE;
            return ADM_REJECT;
        }
        if (rx->generation != s->generation) {
            d->reason = PWR_TOUCH_REASON_GENERATION;
            return ADM_REJECT;
        }
        if (rx->arrival_us >= s->bind_deadline_us) {
            d->reason = PWR_TOUCH_REASON_STATE; /* Captured after the window ended. */
            return ADM_REJECT;
        }
        for (i = 0; i < s->net.legal_count && i < PWR_TOUCH_MAX_CHANNELS; i++) {
            if (rx->channel != 0 && s->net.legal[i] == rx->channel) {
                legal = true;
            }
        }
        if (!legal) {
            d->reason = PWR_TOUCH_REASON_CHANNEL;
            return ADM_REJECT;
        }
        return ADM_BIND_REPLY;
    }
    if (s->state == PWR_TOUCH_DISABLED || !s->have_peer || !s->peer_ready) {
        d->reason = PWR_TOUCH_REASON_STATE;
        return ADM_REJECT;
    }
    if (!addr_eq(rx->source, s->peer.addr)) {
        d->reason = PWR_TOUCH_REASON_SOURCE;
        return ADM_REJECT;
    }
    if (rx->generation != s->generation) {
        d->reason = PWR_TOUCH_REASON_GENERATION;
        return ADM_REJECT;
    }
    if (!addr_eq(rx->destination, s->own)) {
        d->reason = PWR_TOUCH_REASON_DESTINATION;
        return ADM_REJECT;
    }
    if (env.type == 8 && env.state == 5 && env.body_len == 0) {
        return ADM_KEEPALIVE;
    }
    if (env.type == 4 && env.state == 5 && env.body_len == 2 && env.body[0] == 0x5A && env.body[1] == 0xA5) {
        return ADM_UNBIND;
    }
    if (((env.type == 4 && env.state == 4) || (env.type == 3 && env.state == 5)) &&
        env.body_len == PWR_TOUCH_CRED_LEN) {
        if (!pwr_touch_decode_credentials(env.body, env.body_len, NULL)) {
            d->reason = PWR_TOUCH_REASON_CREDENTIALS;
            return ADM_REJECT;
        }
        return ADM_CRED;
    }
    if (env.type == 5 && env.state == 5 && env.body_len >= PWR_TOUCH_FRAME_OVERHEAD) {
        if (!parse_frame(env.body, env.body_len, cmd, &why)) {
            d->reason = why;
            d->cmd = env.body_len >= 2 ? env.body[1] : 0;
            return ADM_REJECT;
        }
        return ADM_FRAME;
    }
    d->reason = PWR_TOUCH_REASON_SHAPE;
    return ADM_REJECT;
}

/** Moves to LINKED on a valid poll or a frame after loss. */
static void to_linked(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t now_us)
{
    if (s->state == PWR_TOUCH_LINKED) {
        return;
    }
    if (!s->have_ka) {
        s->have_ka = true;
        s->ka_us = now_us;
    }
    set_state(s, out, now_us, PWR_TOUCH_LINKED);
}

/**
 * Maps one decoded AA command to its owner action, updates the RAM cmd 3 limits, and fills the diagnostic. Shared by the
 * ESP-NOW path and the HTTP path, so both transports use one selector mapping. It touches no link state and sends nothing.
 * The poll has no action: the caller handles it.
 */
static void command_action(pwr_touch_logic_t *s, int64_t arrival_us, const pwr_touch_command_t *c,
                           pwr_touch_effects_t *out)
{
    pwr_touch_action_t *a = &out->action; /* Action to fill. */

    a->arrival_us = arrival_us;
    switch (c->kind) {
    case PWR_TOUCH_CMD_POLL:
        return;
    case PWR_TOUCH_CMD_SET:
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
        case PWR_TOUCH_SEL_COUNTDOWN:
            a->on = false;
            if (c->value == 1) {
                a->kind = PWR_TOUCH_ACT_CD_START;
            } else if (c->value == 3) {
                a->kind = PWR_TOUCH_ACT_CD_PAUSE;
            } else if (c->value == 0 || c->value == 2) {
                a->kind = PWR_TOUCH_ACT_CD_CANCEL;
            } /* Another value is admitted and ignored, as the stock setter ignores a value above 3. */
            break;
        default:
            a->on = false;
            break;
        }
        break;
    case PWR_TOUCH_CMD_LIMIT:
        /* No owner action: the raw value (degrees x 2 plus the switch in bit 0) stays in RAM and the status frame echoes it.
         * A first arrival or a changed value publishes the state so the web UI and Home Assistant show it; a repeat does not. */
        if (c->selector == 0) {
            out->publish = out->publish || !s->bed_limit_seen || s->bed_limit_raw != c->value;
            s->bed_limit_raw = c->value;
            s->bed_limit_seen = true;
        } else {
            out->publish = out->publish || !s->nozzle_limit_seen || s->nozzle_limit_raw != c->value;
            s->nozzle_limit_raw = c->value;
            s->nozzle_limit_seen = true;
        }
        break;
    case PWR_TOUCH_CMD_DURATION:
        a->kind = PWR_TOUCH_ACT_DURATION;
        a->seconds = c->seconds;
        break;
    case PWR_TOUCH_CMD_ENERGY_RESET:
        a->kind = PWR_TOUCH_ACT_ENERGY_RESET;
        break;
    case PWR_TOUCH_CMD_CREDENTIALS:
        a->kind = PWR_TOUCH_ACT_CREDENTIALS;
        pwr_touch_decode_credentials(c->payload, c->n, &a->cred);
        break;
    case PWR_TOUCH_CMD_UNKNOWN:
    default:
        break;
    }
    /* Diagnostics: a safe short copy of every admitted noncredential command except the poll. A command 0, 6, or 7 is
     * admitted and ignored, so it is not the unknown-command rejection reason. */
    out->diag.reason = PWR_TOUCH_REASON_ADMITTED;
    out->diag.type = 5;
    out->diag.state = 5;
    out->diag.cmd = c->cmd;
    out->diag.declared_len = c->n;
    if (c->kind != PWR_TOUCH_CMD_CREDENTIALS && c->n != 0) {
        out->diag.data_len = c->n < PWR_TOUCH_DIAG_DATA ? c->n : PWR_TOUCH_DIAG_DATA;
        memcpy(out->diag.data, c->payload, out->diag.data_len);
    }
}

/** Applies an admitted ESP-NOW AA command: the poll reply, the link-up after credentials, and the shared action mapping. */
static void apply_command(pwr_touch_logic_t *s, const pwr_touch_rx_t *rx, const pwr_touch_command_t *c,
                          int64_t now_us, pwr_touch_effects_t *out)
{
    if (c->kind == PWR_TOUCH_CMD_POLL) {
        out->action.arrival_us = rx->arrival_us;
        to_linked(s, out, now_us);
        tx_add(out, PWR_TOUCH_TX_STATUS, s->peer.addr);
        return;
    }
    command_action(s, rx->arrival_us, c, out);
    if (c->kind == PWR_TOUCH_CMD_CREDENTIALS && s->state == PWR_TOUCH_HELLO && !s->linkup_sent) {
        send_linkup(s, out, now_us);
    }
}

/**
 * Handles one raw AA frame that arrived over HTTP. It decodes the frame and uses the shared action mapping. It never
 * changes the link state, the ESP-NOW presence time, or the peer, and it sends nothing: the HTTP path is not a link.
 * A valid frame is an HTTP contact. A poll has no effect. A malformed frame fills only the diagnostic.
 * Returns true when the frame decoded and the contact counts.
 */
static bool handle_http_frame(pwr_touch_logic_t *s, const pwr_touch_rx_t *rx, pwr_touch_effects_t *out)
{
    pwr_touch_command_t cmd;  /* Decoded AA command. */
    pwr_touch_reason_t why;   /* Frame rejection reason. */

    memset(&cmd, 0, sizeof(cmd));
    if (!parse_frame(rx->data, rx->length, &cmd, &why)) {
        out->diag.reason = why;
        out->diag.type = 5;
        out->diag.state = 5;
        out->diag.cmd = rx->length >= 2 ? rx->data[1] : 0;
        out->diag.declared_len = rx->length;
        return false;
    }
    command_action(s, rx->arrival_us, &cmd, out);
    return true;
}

/** Records one HTTP contact and re-evaluates the countdown pause. It changes no link state and no peer. */
static void http_contact(pwr_touch_logic_t *s, pwr_touch_effects_t *out, int64_t at, int64_t now_us)
{
    if (!s->have_http) {
        out->publish = true; /* The first contact fills http_last_s. */
    }
    if (!s->have_http || at > s->http_last_us) {
        s->http_last_us = at;
    }
    s->have_http = true;
    update_pause(s, out, now_us);
}

/** Returns true when ch is one of the legal channels of the country. */
static bool channel_legal(const pwr_touch_logic_t *s, uint8_t ch)
{
    uint8_t i; /* Channel index. */

    for (i = 0; i < s->net.legal_count && i < PWR_TOUCH_MAX_CHANNELS; i++) {
        if (s->net.legal[i] == ch) {
            return true;
        }
    }
    return false;
}

/** Handles one received message. */
static void handle_rx(pwr_touch_logic_t *s, const pwr_touch_rx_t *rx, int64_t now_us, pwr_touch_effects_t *out)
{
    pwr_touch_command_t cmd;  /* Decoded AA command. */
    pwr_touch_diag_t diag;    /* Diagnostic of a rejection. */
    adm_t kind;               /* Admission result. */
    int64_t at;               /* Arrival time, never later than now. */

    memset(&cmd, 0, sizeof(cmd));
    kind = admit(s, rx, &cmd, &diag);
    if (kind == ADM_REJECT) {
        out->diag = diag;
        return;
    }
    at = rx->arrival_us > now_us ? now_us : rx->arrival_us;
    if (kind == ADM_BIND_REPLY) {
        diag.reason = PWR_TOUCH_REASON_BIND_REPLY; /* Every message while binding is logged, the admitted reply too. */
        out->diag = diag;
        /* Candidate accepted: the replaced peer stays installed until the candidate is. */
        s->have_prev = s->have_peer;
        s->prev = s->peer;
        s->have_peer = true;
        memcpy(s->peer.addr, rx->source, 6);
        s->peer.channel = rx->channel;
        s->peer_ready = false;
        s->cand_pending = true;
        s->generation++;
        s->has_rx = false;
        s->have_ka = false;
        s->linkup_sent = false;
        s->bcast_ready = false;
        s->adv_on = false;
        s->bind_deadline_us = 0;
        s->dwell_due_us = 0;
        s->transport_error = false;
        out->peer.remove_broadcast = true;
        out->peer.add_peer = true;
        out->peer.peer = s->peer;
        out->peer.generation = s->generation;
        set_state(s, out, now_us, PWR_TOUCH_HELLO);
        net_request(s, out, PWR_TOUCH_NET_BOUND, s->peer.channel, false);
        out->publish = true;
        return;
    }
    /* Channel follow: the bound peer arrived on another legal channel, so the router or the Touch moved. Store it and
     * hold the same policy on the new channel. A bind reply is handled above and never follows. */
    if (rx->channel != 0 && rx->channel != s->peer.channel && channel_legal(s, rx->channel)) {
        s->peer.channel = rx->channel;
        record_issue(s, out, PWR_TOUCH_REC_WRITE, &s->peer);
        net_request(s, out, PWR_TOUCH_NET_BOUND, s->peer.channel, false);
    }
    /* An admitted peer frame refreshes presence. */
    if (!s->has_rx || at > s->last_rx_us) {
        s->last_rx_us = at;
    }
    if (!s->has_rx) {
        out->publish = true;
    }
    s->has_rx = true;
    switch (kind) {
    case ADM_UNBIND:
        do_unbind(s, out, now_us, false);
        return;
    case ADM_KEEPALIVE:
        break;
    case ADM_CRED: {
        out->action.kind = PWR_TOUCH_ACT_CREDENTIALS;
        out->action.arrival_us = rx->arrival_us;
        pwr_touch_decode_credentials(rx->data + PWR_TOUCH_ENV_LEN, PWR_TOUCH_CRED_LEN, &out->action.cred);
        if (s->state == PWR_TOUCH_HELLO && !s->linkup_sent) {
            send_linkup(s, out, now_us);
        }
        break;
    }
    case ADM_FRAME:
        apply_command(s, rx, &cmd, now_us, out);
        break;
    default:
        break;
    }
    if (s->state == PWR_TOUCH_LOST) {
        to_linked(s, out, now_us); /* Any admitted frame restores a lost link. */
    }
}

/* ------------------------------------------------------------------------------------------
 * Events and timers
 * ---------------------------------------------------------------------------------------- */

/** Handles the completion of an effect. */
static void handle_done(pwr_touch_logic_t *s, const pwr_touch_input_t *ev, int64_t now_us, pwr_touch_effects_t *out)
{
    switch (ev->done) {
    case PWR_TOUCH_DONE_PEER_ADD:
        if (ev->generation != s->generation || !s->have_peer || s->peer_ready) {
            return; /* Stale or unexpected. */
        }
        if (ev->ok) {
            s->peer_ready = true;
            s->transport_error = false;
            if (s->cand_pending) {
                s->cand_pending = false;
                if (s->have_prev && !addr_eq(s->prev.addr, s->peer.addr)) {
                    memcpy(out->peer.remove[out->peer.remove_count++], s->prev.addr, 6);
                }
                s->have_prev = false;
                record_issue(s, out, PWR_TOUCH_REC_WRITE, &s->peer);
            }
            start_hello(s, out, now_us);
        } else {
            if (s->cand_pending) {
                /* The candidate failed: restore the old peer, or disable without one. */
                memcpy(out->peer.remove[out->peer.remove_count++], s->peer.addr, 6);
                s->cand_pending = false;
                s->generation++;
                s->have_peer = s->have_prev;
                s->peer = s->prev;
                s->peer_ready = false; /* The old peer was removed when the window opened: it is installed again below. */
                s->have_prev = false;
            } else {
                s->have_peer = false; /* The stored record stays untouched. */
                s->generation++;
            }
            s->transport_error = true;
            if (s->have_peer) {
                /* Install the old peer again; the hello follows the completion of that install. */
                s->has_rx = false;
                s->have_ka = false;
                s->linkup_sent = false;
                out->peer.add_peer = true;
                out->peer.peer = s->peer;
                out->peer.generation = s->generation;
                set_state(s, out, now_us, PWR_TOUCH_HELLO);
                net_request(s, out, PWR_TOUCH_NET_BOUND, s->peer.channel, true);
            } else {
                set_state(s, out, now_us, PWR_TOUCH_DISABLED);
                net_request(s, out, PWR_TOUCH_NET_RELEASE, 0, false);
            }
        }
        out->publish = true;
        break;
    case PWR_TOUCH_DONE_BROADCAST_ADD:
        if (s->state != PWR_TOUCH_BINDING || ev->generation != s->generation) {
            return;
        }
        if (ev->ok) {
            s->bcast_ready = true;
            if (s->bind_phase == PHASE_DWELL || s->bind_phase == PHASE_KEEP) {
                advertise(s, out, now_us);
            }
        } else {
            s->transport_error = true;
            end_bind(s, out, now_us);
        }
        break;
    case PWR_TOUCH_DONE_RECORD:
        if (s->rec_kind == PWR_TOUCH_REC_NONE || ev->generation != s->rec_gen) {
            return; /* A newer intent replaced this one. */
        }
        s->rec_inflight = false;
        if (ev->ok) {
            s->saved = s->rec_kind == PWR_TOUCH_REC_WRITE;
            s->rec_kind = PWR_TOUCH_REC_NONE;
            s->rec_retry_us = 0;
        } else {
            s->rec_retry_us = now_us + PWR_TOUCH_RECORD_RETRY_US;
        }
        out->publish = true;
        break;
    default:
        break;
    }
}

/** Handles a new network status outside the bind window. */
static void handle_net(pwr_touch_logic_t *s, const pwr_touch_net_t *net, int64_t now_us, pwr_touch_effects_t *out)
{
    bool changed = net->conflict != s->net.conflict || net->station_up != s->net.station_up ||
                   net->station_channel != s->net.station_channel; /* Visible fields changed. */

    s->net = *net;
    if (s->net.legal_count > PWR_TOUCH_MAX_CHANNELS) {
        s->net.legal_count = PWR_TOUCH_MAX_CHANNELS;
    }
    if (s->state == PWR_TOUCH_BINDING) {
        bind_net(s, out, now_us);
    }
    if (changed) {
        out->publish = true;
    }
}

/** Runs every due timer once. */
static void run_timers(pwr_touch_logic_t *s, int64_t now_us, pwr_touch_effects_t *out)
{
    if (s->state == PWR_TOUCH_BINDING) {
        bind_timers(s, out, now_us);
    } else if (s->state == PWR_TOUCH_HELLO && s->peer_ready) {
        if (now_us - s->hello_us >= PWR_TOUCH_HELLO_RETRY_US) {
            start_hello(s, out, now_us); /* One retry, however late the wake. */
        } else if (!s->linkup_sent && now_us - s->hello_us >= PWR_TOUCH_LINKUP_FALLBACK_US) {
            send_linkup(s, out, now_us);
        }
    } else if (s->state == PWR_TOUCH_LINKED && s->has_rx && now_us - s->last_rx_us >= PWR_TOUCH_LOST_AFTER_US) {
        set_state(s, out, now_us, PWR_TOUCH_LOST);
        net_request(s, out, PWR_TOUCH_NET_BOUND, s->peer.channel, true); /* One request per loss episode: LOST is left only by a frame. */
        out->publish = true;
    }
    if ((s->state == PWR_TOUCH_LINKED || s->state == PWR_TOUCH_LOST) && s->have_ka &&
        now_us - s->ka_us >= PWR_TOUCH_KEEPALIVE_US) {
        tx_add(out, PWR_TOUCH_TX_KEEPALIVE, s->peer.addr);
        s->ka_us = now_us;
    }
    if (s->rec_kind != PWR_TOUCH_REC_NONE && !s->rec_inflight && now_us >= s->rec_retry_us) {
        s->rec_inflight = true;
        out->record.kind = s->rec_kind;
        out->record.peer = s->rec_peer;
        out->record.generation = s->rec_gen;
    }
    if (s->have_http && s->state != PWR_TOUCH_LINKED &&
        now_us - s->http_last_us >= PWR_TOUCH_HTTP_PRESENT_US) {
        update_pause(s, out, now_us); /* The HTTP presence window ended: the Touch is unreachable without the link. */
    }
}

/** Handles one event. */
void pwr_touch_logic_event(pwr_touch_logic_t *s, const pwr_touch_input_t *event, int64_t now_us,
                           pwr_touch_effects_t *out)
{
    fx_clear(out);
    if (event->kind == PWR_TOUCH_EV_HTTP_FRAME || event->kind == PWR_TOUCH_EV_HTTP_CONTACT) {
        /* An HTTP event maps to an action and the presence, never to a link change: no boot flush and no link timer, so
         * it neither changes the link nor sends. Only a frame that decodes counts as a contact. */
        bool contact = true; /* The contact counts. */
        int64_t at;          /* Arrival time of the contact. */

        if (event->kind == PWR_TOUCH_EV_HTTP_FRAME) {
            contact = handle_http_frame(s, &event->rx, out);
            at = event->rx.arrival_us;
        } else {
            at = event->contact_us;
        }
        if (contact) {
            http_contact(s, out, at > now_us ? now_us : at, now_us);
        }
        out->generation = s->generation;
        return;
    }
    flush_boot(s, out, now_us);
    switch (event->kind) {
    case PWR_TOUCH_EV_RX:
        handle_rx(s, &event->rx, now_us, out);
        break;
    case PWR_TOUCH_EV_NET:
        handle_net(s, &event->net, now_us, out);
        break;
    case PWR_TOUCH_EV_BIND_START:
        bind_start(s, out, now_us);
        break;
    case PWR_TOUCH_EV_UNBIND:
        do_unbind(s, out, now_us, true);
        break;
    case PWR_TOUCH_EV_DONE:
        handle_done(s, event, now_us, out);
        break;
    case PWR_TOUCH_EV_PREFERENCE:
        if (s->prefer_touch != event->ok) {
            s->prefer_touch = event->ok;
            if (s->have_peer && s->peer_ready && s->state != PWR_TOUCH_BINDING) {
                net_request(s, out, PWR_TOUCH_NET_BOUND, s->peer.channel, true);
            }
        }
        break;
    default:
        break;
    }
    run_timers(s, now_us, out);
    out->generation = s->generation;
}

/** Runs every due timer once. */
void pwr_touch_logic_tick(pwr_touch_logic_t *s, int64_t now_us, pwr_touch_effects_t *out)
{
    fx_clear(out);
    flush_boot(s, out, now_us);
    run_timers(s, now_us, out);
    out->generation = s->generation;
}

/** Returns the earliest due time. */
int64_t pwr_touch_logic_deadline(const pwr_touch_logic_t *s)
{
    int64_t t = INT64_MAX; /* Earliest due time so far. */

    if (s->boot_pending) {
        t = s->boot_us;
    }
    switch (s->state) {
    case PWR_TOUCH_BINDING:
        if (s->bind_deadline_us < t) {
            t = s->bind_deadline_us;
        }
        if ((s->bind_phase == PHASE_DWELL || s->bind_phase == PHASE_RETRY) && s->dwell_due_us < t) {
            t = s->dwell_due_us;
        }
        if ((s->bind_phase == PHASE_DWELL || s->bind_phase == PHASE_KEEP) && s->adv_on && s->bcast_ready &&
            s->adv_due_us < t) {
            t = s->adv_due_us;
        }
        break;
    case PWR_TOUCH_HELLO:
        if (s->peer_ready) {
            if (s->hello_us + PWR_TOUCH_HELLO_RETRY_US < t) {
                t = s->hello_us + PWR_TOUCH_HELLO_RETRY_US;
            }
            if (!s->linkup_sent && s->hello_us + PWR_TOUCH_LINKUP_FALLBACK_US < t) {
                t = s->hello_us + PWR_TOUCH_LINKUP_FALLBACK_US;
            }
        }
        break;
    case PWR_TOUCH_LINKED:
        if (s->has_rx && s->last_rx_us + PWR_TOUCH_LOST_AFTER_US < t) {
            t = s->last_rx_us + PWR_TOUCH_LOST_AFTER_US;
        }
        /* Fall through. */
    case PWR_TOUCH_LOST:
        if (s->have_ka && s->ka_us + PWR_TOUCH_KEEPALIVE_US < t) {
            t = s->ka_us + PWR_TOUCH_KEEPALIVE_US;
        }
        break;
    case PWR_TOUCH_DISABLED:
    default:
        break;
    }
    if (s->rec_kind != PWR_TOUCH_REC_NONE && !s->rec_inflight && s->rec_retry_us < t) {
        t = s->rec_retry_us;
    }
    if (s->have_http && s->state != PWR_TOUCH_LINKED && !s->reported_lost &&
        s->http_last_us + PWR_TOUCH_HTTP_PRESENT_US < t) {
        t = s->http_last_us + PWR_TOUCH_HTTP_PRESENT_US; /* The HTTP presence window keeps the pause off until then. */
    }
    return t;
}

/** Copies the state for publication. */
void pwr_touch_logic_snapshot(const pwr_touch_logic_t *s, int64_t now_us, pwr_touch_snapshot_t *out)
{
    int64_t age; /* Age of the last admitted frame or HTTP contact in microseconds. */

    memset(out, 0, sizeof(*out));
    out->state = s->state;
    out->have_peer = s->have_peer;
    out->reachable = reachable_at(s, now_us);
    if (s->have_peer) {
        memcpy(out->peer, s->peer.addr, 6);
        out->channel = s->peer.channel;
    }
    if (s->has_rx && s->have_peer) {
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
    }
    out->bed_limit_seen = s->bed_limit_seen;
    out->nozzle_limit_seen = s->nozzle_limit_seen;
    out->bed_limit_raw = s->bed_limit_raw;
    out->nozzle_limit_raw = s->nozzle_limit_raw;
    out->wifi_channel = s->net.station_up ? s->net.station_channel : 0;
    out->channel_conflict = s->net.conflict && s->state != PWR_TOUCH_DISABLED && s->state != PWR_TOUCH_BINDING;
    out->persist_ok = s->rec_kind == PWR_TOUCH_REC_NONE;
    if (s->transport_error) {
        out->error = PWR_TOUCH_ERR_TRANSPORT;
    } else if (s->rec_kind == PWR_TOUCH_REC_ERASE) {
        out->error = PWR_TOUCH_ERR_ERASE;
    } else if (s->rec_kind == PWR_TOUCH_REC_WRITE) {
        out->error = PWR_TOUCH_ERR_PERSIST;
    } else if (out->channel_conflict && !out->reachable) {
        out->error = PWR_TOUCH_ERR_CONFLICT; /* ESP-NOW diagnostics only: an HTTP contact makes them harmless. */
    } else if (s->state == PWR_TOUCH_LOST && !out->reachable) {
        out->error = PWR_TOUCH_ERR_LOST;
    }
}

bool pwr_touch_action_expired(const pwr_touch_action_t *action, int64_t now_us)
{
    return now_us - action->arrival_us >= PWR_CMD_DEADLINE_US;
}
