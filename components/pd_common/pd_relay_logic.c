/**
 * Wire format and role logic of the printer-data sharing over UDP. Pure C, no ESP-IDF calls, so
 * test/host/relay can compile it. pd_relay.c owns the socket and the task that use this code.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "pd_relay.h"

/** Bytes of the RSSI TLV: id, length, and the int8 value. */
#define RSSI_TLV_LEN 3
/** Bytes of a SNAPSHOT body other than the job name: the fixed TLVs (RSSI included) and the two-byte JOB header. */
#define SNAP_FIXED_LEN (79 + RSSI_TLV_LEN)

/** Writes a little-endian 16-bit value. */
static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}

/** Writes a little-endian 32-bit value. */
static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)(v >> 24);
}

/** Reads a little-endian 16-bit value. */
static uint16_t get_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/** Reads a little-endian 32-bit value. */
static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/** Writes the four bytes of a binary32 value. */
static void put_f32(uint8_t *p, float f)
{
    /* Bit pattern of the float. */
    uint32_t bits;
    memcpy(&bits, &f, sizeof(bits));
    put_u32(p, bits);
}

/** Reads a binary32 value. */
static float get_f32(const uint8_t *p)
{
    /* Bit pattern from the packet. */
    uint32_t bits = get_u32(p);
    /* Decoded value. */
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

/** Writes one TLV with a one-byte value and advances the cursor. */
static void put_tlv_u8(uint8_t *buf, size_t *o, uint8_t id, uint8_t v)
{
    buf[(*o)++] = id;
    buf[(*o)++] = 1;
    buf[(*o)++] = v;
}

/** Writes one TLV with a little-endian 16-bit value and advances the cursor. */
static void put_tlv_u16(uint8_t *buf, size_t *o, uint8_t id, uint16_t v)
{
    buf[(*o)++] = id;
    buf[(*o)++] = 2;
    put_u16(buf + *o, v);
    *o += 2;
}

/** Writes one TLV with a little-endian 32-bit value and advances the cursor. */
static void put_tlv_u32(uint8_t *buf, size_t *o, uint8_t id, uint32_t v)
{
    buf[(*o)++] = id;
    buf[(*o)++] = 4;
    put_u32(buf + *o, v);
    *o += 4;
}

/** Writes one TLV with a binary32 value and advances the cursor. */
static void put_tlv_f32(uint8_t *buf, size_t *o, uint8_t id, float v)
{
    buf[(*o)++] = id;
    buf[(*o)++] = 4;
    put_f32(buf + *o, v);
    *o += 4;
}

size_t pd_relay_encode(uint8_t *buf, size_t cap, pd_relay_type_t type, const char *serial,
                       const pd_relay_rank_t *self, const pd_printer_snapshot_t *snap, int64_t now_us)
{
    /* A snapshot goes into the body; the other types have only the RSSI field after the header. */
    bool with_snap = type == PD_RELAY_T_SNAPSHOT && snap != NULL;
    /* Length of the job name without its zero, at most 63. */
    size_t job_len = 0;
    if (with_snap) {
        while (job_len < sizeof(snap->job) - 1 && snap->job[job_len] != 0) {
            job_len++;
        }
    }
    /* Length of the packet, and the write cursor. */
    size_t need = PD_RELAY_HDR_LEN + (with_snap ? SNAP_FIXED_LEN + job_len : RSSI_TLV_LEN);
    size_t o;
    if (cap < need) {
        return 0;
    }

    buf[0] = 'P';
    buf[1] = 'D';
    buf[2] = 'S';
    buf[3] = 'R';
    buf[4] = (uint8_t)PD_RELAY_PROTO_MAJOR;
    buf[5] = self->rev;
    buf[6] = (uint8_t)type;
    /* Serial, cut so that the last byte of the field stays a zero. */
    memset(buf + 7, 0, PD_LEN_SERIAL);
    /* Length of the copied serial. */
    size_t slen = strlen(serial);
    if (slen > PD_LEN_SERIAL - 1) {
        slen = PD_LEN_SERIAL - 1;
    }
    memcpy(buf + 7, serial, slen);
    memcpy(buf + 31, self->mac, sizeof(self->mac));
    o = PD_RELAY_HDR_LEN;
    if (!with_snap) {
        put_tlv_u8(buf, &o, PD_RELAY_TLV_RSSI, (uint8_t)self->rssi);
        return o;
    }

    put_tlv_u8(buf, &o, 1, (uint8_t)snap->link);
    put_tlv_u8(buf, &o, 2, (uint8_t)snap->phase);
    put_tlv_u8(buf, &o, 3, (uint8_t)snap->progress);
    put_tlv_u8(buf, &o, 4, (uint8_t)snap->fan);
    put_tlv_u32(buf, &o, 5, (uint32_t)snap->remaining_min);
    put_tlv_u32(buf, &o, 6, (uint32_t)snap->layer);
    put_tlv_u32(buf, &o, 7, (uint32_t)snap->total_layers);
    put_tlv_f32(buf, &o, 8, snap->nozzle);
    put_tlv_f32(buf, &o, 9, snap->nozzle_target);
    put_tlv_f32(buf, &o, 10, snap->bed);
    put_tlv_f32(buf, &o, 11, snap->bed_target);
    put_tlv_u16(buf, &o, 12, (uint16_t)snap->stage);
    put_tlv_u8(buf, &o, 13, (uint8_t)((snap->error ? 1 : 0) | (snap->warning ? 2 : 0)));
    put_tlv_u32(buf, &o, 14, snap->print_error);
    put_tlv_u32(buf, &o, 15, snap->job_gen);
    buf[o++] = 16;
    buf[o++] = (uint8_t)job_len;
    memcpy(buf + o, snap->job, job_len);
    o += job_len;
    put_tlv_u8(buf, &o, PD_RELAY_TLV_RSSI, (uint8_t)self->rssi);
    /* Age of the last valid report, 0xFFFF when the sender has none. */
    uint16_t age = 0xFFFF;
    if (snap->last_report_us != 0) {
        /* Age in seconds, clamped to the field range. */
        int64_t age_s = now_us - snap->last_report_us;
        if (age_s < 0) {
            age_s = 0;
        }
        age_s /= 1000000;
        age = age_s > 65534 ? 65534 : (uint16_t)age_s;
    }
    put_tlv_u16(buf, &o, 17, age);
    return o;
}

/** Reads the RSSI field from the body of a packet. Returns PD_RELAY_RSSI_UNKNOWN when it is missing or malformed. */
static int8_t body_rssi(const uint8_t *buf, size_t len)
{
    /* Read cursor over the body. */
    size_t o = PD_RELAY_HDR_LEN;
    while (len - o >= 2) {
        /* Field id and value length. */
        uint8_t id = buf[o];
        uint8_t tl = buf[o + 1];
        if (len - o - 2 < tl) {
            break;
        }
        if (id == PD_RELAY_TLV_RSSI) {
            return tl == 1 ? (int8_t)buf[o + 2] : (int8_t)PD_RELAY_RSSI_UNKNOWN;
        }
        o += 2u + tl;
    }
    return (int8_t)PD_RELAY_RSSI_UNKNOWN;
}

bool pd_relay_decode_hdr(const uint8_t *buf, size_t len, pd_relay_hdr_t *out)
{
    if (len < PD_RELAY_HDR_LEN || buf[0] != 'P' || buf[1] != 'D' || buf[2] != 'S' || buf[3] != 'R') {
        return false;
    }
    if (buf[4] != PD_RELAY_PROTO_MAJOR || buf[6] < PD_RELAY_T_CLAIM || buf[6] > PD_RELAY_T_REQUEST_FULL) {
        return false;
    }
    /* Position of the serial terminator inside the field, or NULL when the field has none. */
    const uint8_t *zero = memchr(buf + 7, 0, PD_LEN_SERIAL);
    if (zero == NULL || zero == buf + 7) {
        return false;
    }
    out->type = (pd_relay_type_t)buf[6];
    out->from.rev = buf[5];
    out->from.rssi = body_rssi(buf, len);
    memcpy(out->from.mac, buf + 31, sizeof(out->from.mac));
    memset(out->serial, 0, sizeof(out->serial));
    memcpy(out->serial, buf + 7, (size_t)(zero - (buf + 7)));
    return true;
}

bool pd_relay_decode_snapshot(const uint8_t *buf, size_t len, int64_t now_us, pd_printer_snapshot_t *out,
                              uint32_t *peer_job_gen)
{
    /* Snapshot that starts as "nothing known", the same as pd_bp_reset leaves it. */
    pd_printer_snapshot_t s;
    memset(&s, 0, sizeof(s));
    s.source = PD_SRC_NONE;
    s.link = PD_LINK_OFF;
    s.phase = PD_PHASE_UNKNOWN;
    s.progress = -1;
    s.fan = -1;
    s.remaining_min = -1;
    s.layer = -1;
    s.total_layers = -1;
    s.nozzle = NAN;
    s.nozzle_target = NAN;
    s.bed = NAN;
    s.bed_target = NAN;
    s.stage = -1;
    /* Read cursor, the LINK flag, the AGE_S value, and the sender's job counter. */
    size_t o = PD_RELAY_HDR_LEN;
    bool have_link = false;
    uint16_t age_s = 0xFFFF;
    uint32_t job_gen = 0;
    while (o < len) {
        /* Field id and value length. A field has to fit in the packet as a whole. */
        uint8_t id, tl;
        if (len - o < 2) {
            return false;
        }
        id = buf[o];
        tl = buf[o + 1];
        if (len - o - 2 < tl) {
            return false;
        }
        /* Field value. */
        const uint8_t *v = buf + o + 2;
        switch (id) {
        case 1:
            if (tl != 1 || v[0] > 6) {
                return false;
            }
            s.link = (pd_link_t)v[0];
            have_link = true;
            break;
        case 2:
            if (tl != 1 || v[0] > 6) {
                return false;
            }
            s.phase = (pd_phase_t)v[0];
            break;
        case 3:
            if (tl != 1) {
                return false;
            }
            s.progress = (int8_t)v[0];
            break;
        case 4:
            if (tl != 1) {
                return false;
            }
            s.fan = (int8_t)v[0];
            break;
        case 5:
            if (tl != 4) {
                return false;
            }
            s.remaining_min = (int32_t)get_u32(v);
            break;
        case 6:
            if (tl != 4) {
                return false;
            }
            s.layer = (int32_t)get_u32(v);
            break;
        case 7:
            if (tl != 4) {
                return false;
            }
            s.total_layers = (int32_t)get_u32(v);
            break;
        case 8:
            if (tl != 4) {
                return false;
            }
            s.nozzle = get_f32(v);
            break;
        case 9:
            if (tl != 4) {
                return false;
            }
            s.nozzle_target = get_f32(v);
            break;
        case 10:
            if (tl != 4) {
                return false;
            }
            s.bed = get_f32(v);
            break;
        case 11:
            if (tl != 4) {
                return false;
            }
            s.bed_target = get_f32(v);
            break;
        case 12:
            if (tl != 2) {
                return false;
            }
            s.stage = (int16_t)get_u16(v);
            break;
        case 13:
            if (tl != 1) {
                return false;
            }
            s.error = (v[0] & 1) != 0;
            s.warning = (v[0] & 2) != 0;
            break;
        case 14:
            if (tl != 4) {
                return false;
            }
            s.print_error = get_u32(v);
            break;
        case 15:
            if (tl != 4) {
                return false;
            }
            job_gen = get_u32(v);
            s.job_gen = job_gen;
            break;
        case 16:
            if (tl > sizeof(s.job) - 1) {
                return false;
            }
            memcpy(s.job, v, tl);
            s.job[tl] = 0;
            break;
        case PD_RELAY_TLV_RSSI:
            /* The value reaches the logic through the header; here only the length is checked. */
            if (tl != 1) {
                return false;
            }
            break;
        case 17:
            if (tl != 2) {
                return false;
            }
            age_s = get_u16(v);
            break;
        default:
            /* A field from a newer sender that this build does not know. */
            break;
        }
        o += 2 + tl;
    }
    if (!have_link) {
        return false;
    }
    if (age_s != 0xFFFF) {
        /* Report time from the age, kept above zero so it stays a valid time. */
        int64_t last = now_us - (int64_t)age_s * 1000000;
        s.last_report_us = last < 1 ? 1 : last;
    }
    *out = s;
    *peer_job_gen = job_gen;
    return true;
}

int pd_relay_rank_cmp(const pd_relay_rank_t *a, const pd_relay_rank_t *b)
{
    if (a->rev != b->rev) {
        return a->rev > b->rev ? 1 : -1;
    }
    if (a->rssi != b->rssi) {
        /* Unknown is -128, so it ranks below every real value without a special case. */
        return a->rssi > b->rssi ? 1 : -1;
    }
    /* MAC order, where the lower address wins. */
    int c = memcmp(a->mac, b->mac, sizeof(a->mac));
    return c < 0 ? 1 : c > 0 ? -1 : 0;
}

/**
 * Compares two ranks by revision and MAC only. Two devices that both hold a working relay use this
 * order, so a fluctuating signal never decides which of them keeps the connection.
 */
static int rank_cmp_stable(const pd_relay_rank_t *a, const pd_relay_rank_t *b)
{
    if (a->rev != b->rev) {
        return a->rev > b->rev ? 1 : -1;
    }
    /* MAC order, where the lower address wins. */
    int c = memcmp(a->mac, b->mac, sizeof(a->mac));
    return c < 0 ? 1 : c > 0 ? -1 : 0;
}

void pd_rl_init(pd_relay_logic_t *rl, const uint8_t mac[6], uint8_t rev)
{
    memset(rl, 0, sizeof(*rl));
    memcpy(rl->self.mac, mac, sizeof(rl->self.mac));
    rl->self.rev = rev;
    rl->self.rssi = (int8_t)PD_RELAY_RSSI_UNKNOWN;
    rl->role = PD_RELAY_OFF;
}

/** Forgets the relay lead tracking and the RSSI hold timer. */
static void reset_relay_track(pd_relay_logic_t *rl)
{
    rl->lead_valid = false;
    rl->hold_since_us = 0;
}

void pd_rl_config(pd_relay_logic_t *rl, bool active, const char *serial, bool clear_lock, int64_t now_us,
                  uint32_t jitter_us)
{
    rl->active = active;
    if (strcasecmp(rl->serial, serial) != 0) {
        /* Another printer: forget every peer and start the role decision again. */
        snprintf(rl->serial, sizeof(rl->serial), "%s", serial);
        rl->auth_lock = false;
        rl->best_valid = false;
        rl->snap_valid = false;
        rl->heard_snap_us = 0;
        reset_relay_track(rl);
        rl->role = PD_RELAY_OFF;
        rl->role_since_us = now_us;
        rl->claim_sent_us = 0;
        rl->snap_sent_us = 0;
    }
    if (clear_lock) {
        rl->auth_lock = false;
    }
    if (!active) {
        if (rl->role != PD_RELAY_OFF) {
            rl->role = PD_RELAY_OFF;
            rl->role_since_us = now_us;
        }
        rl->best_valid = false;
        rl->snap_valid = false;
        rl->heard_snap_us = 0;
        reset_relay_track(rl);
        return;
    }
    if (rl->role == PD_RELAY_OFF) {
        /* Listen first, so an existing relay keeps the connection without a gap. */
        rl->role = PD_RELAY_LISTEN;
        rl->role_since_us = now_us;
        rl->listen_until_us = now_us + PD_RELAY_LISTEN_US + (int64_t)jitter_us;
        rl->claim_sent_us = 0;
        rl->snap_sent_us = 0;
    }
}

/** Returns true when a SNAPSHOT of a working relay was applied within PD_RELAY_PEER_US. */
static bool relay_present(const pd_relay_logic_t *rl, int64_t now_us)
{
    return rl->snap_valid && now_us - rl->snap_us <= PD_RELAY_PEER_US;
}

/** Restarts, keeps, or clears the hold timer from the current RSSI margin over the followed relay. */
static void update_hold(pd_relay_logic_t *rl, int64_t now_us)
{
    /* Roles that can still decide to claim, and the margin of this sample. */
    bool deciding = rl->role == PD_RELAY_LISTEN || rl->role == PD_RELAY_CLAIM || rl->role == PD_RELAY_FOLLOW;
    bool margin = deciding && relay_present(rl, now_us) && rl->self.rev == rl->snap_from.rev &&
                  rl->self.rssi != PD_RELAY_RSSI_UNKNOWN &&
                  (int)rl->self.rssi >= (int)rl->snap_from.rssi + PD_RELAY_RSSI_MARGIN_DB;
    if (!margin) {
        rl->hold_since_us = 0;
    } else if (rl->hold_since_us == 0) {
        rl->hold_since_us = now_us;
    }
}

void pd_rl_set_rssi(pd_relay_logic_t *rl, int8_t dbm, int64_t now_us)
{
    rl->self.rssi = dbm;
    update_hold(rl, now_us);
}

/**
 * Returns true when this device may take the connection from the working relay it follows: it has a
 * higher revision (at once), or the same revision and the RSSI margin held for PD_RELAY_RSSI_HOLD_US
 * while the relay led for at least PD_RELAY_MIN_LEAD_US. A lower revision never takes over.
 */
static bool may_take_over(const pd_relay_logic_t *rl, int64_t now_us)
{
    if (rl->self.rev != rl->snap_from.rev) {
        return rl->self.rev > rl->snap_from.rev;
    }
    /* The relay led long enough, counted from its first SNAPSHOT. */
    bool led = rl->lead_valid && memcmp(rl->lead_mac, rl->snap_from.mac, sizeof(rl->lead_mac)) == 0 &&
               now_us - rl->lead_since_us >= PD_RELAY_MIN_LEAD_US;
    return led && rl->hold_since_us != 0 && now_us - rl->hold_since_us >= PD_RELAY_RSSI_HOLD_US;
}

pd_relay_heard_t pd_rl_heard(pd_relay_logic_t *rl, const pd_relay_hdr_t *h, uint32_t ip, uint32_t peer_job_gen,
                             int64_t now_us, bool *new_job)
{
    *new_job = false;
    if (!rl->active || strcasecmp(h->serial, rl->serial) != 0) {
        return PD_RELAY_HEARD_IGNORED;
    }
    if (memcmp(h->from.mac, rl->self.mac, sizeof(rl->self.mac)) == 0) {
        return PD_RELAY_HEARD_IGNORED;
    }
    if (h->type == PD_RELAY_T_CLAIM || h->type == PD_RELAY_T_SNAPSHOT) {
        /* The same device keeps its slot, so a changed signal updates the stored rank. */
        bool same = memcmp(h->from.mac, rl->best.mac, sizeof(rl->best.mac)) == 0;
        /* Track the best-ranked device for this serial. */
        if (!rl->best_valid || now_us - rl->best_us > PD_RELAY_PEER_US || same ||
            pd_relay_rank_cmp(&h->from, &rl->best) > 0) {
            rl->best = h->from;
            rl->best_ip = ip;
            rl->best_us = now_us;
            rl->best_valid = true;
            rl->best_is_claim = h->type == PD_RELAY_T_CLAIM;
        }
    }
    switch (h->type) {
    case PD_RELAY_T_CLAIM:
        return PD_RELAY_HEARD_RECORDED;
    case PD_RELAY_T_SNAPSHOT:
        rl->heard_snap_us = now_us;
        if (rl->role == PD_RELAY_DIRECT || rl->role == PD_RELAY_OFF) {
            return PD_RELAY_HEARD_RECORDED;
        }
        /* Apply the snapshot of the device that is allowed to send it. */
        if (rl->snap_valid && now_us - rl->snap_us <= PD_RELAY_PEER_US &&
            memcmp(h->from.mac, rl->snap_from.mac, sizeof(rl->snap_from.mac)) != 0 &&
            rank_cmp_stable(&h->from, &rl->snap_from) <= 0) {
            return PD_RELAY_HEARD_RECORDED;
        }
        *new_job = rl->snap_valid && memcmp(h->from.mac, rl->snap_from.mac, sizeof(rl->snap_from.mac)) == 0 &&
                   peer_job_gen != rl->snap_job_gen;
        /* The lead time starts at the first SNAPSHOT of this relay, or after it was silent. */
        if (!rl->lead_valid || memcmp(rl->lead_mac, h->from.mac, sizeof(rl->lead_mac)) != 0 ||
            now_us - rl->lead_last_us > PD_RELAY_PEER_US) {
            memcpy(rl->lead_mac, h->from.mac, sizeof(rl->lead_mac));
            rl->lead_since_us = now_us;
            rl->lead_valid = true;
        }
        rl->lead_last_us = now_us;
        rl->snap_from = h->from;
        rl->snap_ip = ip;
        rl->snap_us = now_us;
        rl->snap_job_gen = peer_job_gen;
        rl->snap_valid = true;
        update_hold(rl, now_us);
        return PD_RELAY_HEARD_APPLY;
    case PD_RELAY_T_REQUEST_FULL:
        return rl->role == PD_RELAY_DIRECT ? PD_RELAY_HEARD_REQUEST : PD_RELAY_HEARD_IGNORED;
    }
    return PD_RELAY_HEARD_IGNORED;
}

/**
 * Returns true when the relay has to yield to the peer it heard last. A peer that sends SNAPSHOTs is
 * another relay and loses by revision and MAC. A challenger that sends CLAIMs beats a working relay
 * only by the revision, RSSI margin, and lead rules, and beats a relay that is still connecting by rank.
 */
static bool relay_yields(const pd_relay_logic_t *rl, int64_t now_us, bool working)
{
    if (!rl->best_valid || now_us - rl->best_us > PD_RELAY_PEER_US) {
        return false;
    }
    if (!rl->best_is_claim) {
        return rank_cmp_stable(&rl->best, &rl->self) > 0;
    }
    if (!working) {
        return pd_relay_rank_cmp(&rl->best, &rl->self) > 0;
    }
    if (rl->best.rev != rl->self.rev) {
        return rl->best.rev > rl->self.rev;
    }
    return rl->best.rssi != PD_RELAY_RSSI_UNKNOWN &&
           (int)rl->best.rssi >= (int)rl->self.rssi + PD_RELAY_RSSI_MARGIN_DB &&
           now_us - rl->role_since_us >= PD_RELAY_MIN_LEAD_US;
}

pd_relay_send_t pd_rl_tick(pd_relay_logic_t *rl, int64_t now_us, pd_link_t own_link, bool snap_changed)
{
    /* Peer facts that every rule below uses. */
    bool best_alive = rl->best_valid && now_us - rl->best_us <= PD_RELAY_PEER_US;
    bool outranked = best_alive && pd_relay_rank_cmp(&rl->best, &rl->self) > 0;
    bool quiet = rl->heard_snap_us == 0 || now_us - rl->heard_snap_us >= PD_RELAY_QUIET_US;
    /* A working relay is heard: its SNAPSHOTs decide, not the base order. */
    bool relay = relay_present(rl, now_us);
    /* Own link works, so this device is a working relay in DIRECT. */
    bool working = own_link == PD_LINK_LIVE || own_link == PD_LINK_STALE || own_link == PD_LINK_OFFLINE;
    /* Role before the rules, to detect a change. */
    pd_relay_role_t was = rl->role;

    if (rl->role == PD_RELAY_OFF) {
        return PD_RELAY_SEND_NONE;
    }
    update_hold(rl, now_us);
    if (rl->role == PD_RELAY_LISTEN) {
        if (now_us >= rl->listen_until_us) {
            bool stand_back = relay ? !may_take_over(rl, now_us) : outranked;
            rl->role = (rl->auth_lock || stand_back) ? PD_RELAY_FOLLOW : PD_RELAY_CLAIM;
        }
    } else if (rl->role == PD_RELAY_CLAIM) {
        /* A claimant that still hears a SNAPSHOT keeps claiming only while it may take the relay over. */
        bool stand_back = (relay && !quiet) ? !may_take_over(rl, now_us) : outranked;
        if (rl->auth_lock || stand_back) {
            rl->role = PD_RELAY_FOLLOW;
        } else if (now_us - rl->role_since_us >= PD_RELAY_CLAIM_HOLD_US && quiet) {
            rl->role = PD_RELAY_DIRECT;
        }
    } else if (rl->role == PD_RELAY_DIRECT) {
        if (own_link == PD_LINK_AUTH_FAILED) {
            rl->auth_lock = true;
            rl->role = PD_RELAY_FOLLOW;
        } else if (relay_yields(rl, now_us, working)) {
            rl->role = PD_RELAY_FOLLOW;
        }
    } else if (rl->role == PD_RELAY_FOLLOW && !rl->auth_lock && (relay ? may_take_over(rl, now_us) : !outranked)) {
        rl->role = PD_RELAY_CLAIM;
    }
    if (rl->role != was) {
        rl->role_since_us = now_us;
        rl->claim_sent_us = 0;
        rl->snap_sent_us = 0;
    }

    if (rl->role == PD_RELAY_CLAIM ||
        (rl->role == PD_RELAY_DIRECT && (own_link == PD_LINK_CONNECTING || own_link == PD_LINK_WAITING))) {
        /* Claim again while connecting, so followers keep their data and stay followers. */
        if (rl->claim_sent_us == 0 || now_us - rl->claim_sent_us >= PD_RELAY_CLAIM_PERIOD_US) {
            rl->claim_sent_us = now_us;
            return PD_RELAY_SEND_CLAIM;
        }
        return PD_RELAY_SEND_NONE;
    }
    if (rl->role == PD_RELAY_DIRECT && working) {
        if (rl->snap_sent_us == 0 || now_us - rl->snap_sent_us >= PD_RELAY_SNAP_PERIOD_US ||
            (snap_changed && now_us - rl->snap_sent_us >= PD_RELAY_SNAP_MIN_US)) {
            rl->snap_sent_us = now_us;
            return PD_RELAY_SEND_SNAPSHOT;
        }
    }
    return PD_RELAY_SEND_NONE;
}

bool pd_rl_peer_alive(const pd_relay_logic_t *rl, int64_t now_us)
{
    return rl->snap_valid && now_us - rl->snap_us <= PD_RELAY_PEER_US;
}
