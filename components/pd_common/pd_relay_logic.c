/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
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
/** Bytes of the ELECT TLV of a CLAIM: id, length, the flags byte, and the int8 election RSSI. */
#define ELECT_TLV_LEN 4
/** Bytes of the WARNING_CODE TLV: id, length, the attr word, and the code word. */
#define WARNING_TLV_LEN 10
/** First protocol revision whose CLAIM carries the ELECT field. */
#define ELECT_FIRST_REV 3
/** Bytes of a SNAPSHOT body other than the job name: the fixed TLVs (RSSI included) and the two-byte JOB header. */
#define SNAP_FIXED_LEN (79 + RSSI_TLV_LEN)
/** Bytes of the heater metadata field before its material string: flags, tray kind, AMS unit, slot, chamber, and four ages. */
#define MATERIAL_FIXED_LEN 14
/** Chamber value in the heater metadata field that means "no value". */
#define MATERIAL_DECI_INVALID INT16_MIN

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

/** Clamp a known age below the 0xFFFF marker for an unknown age. */
static uint16_t wire_seconds(int64_t age_s)
{
    return age_s > 65534 ? 65534 : (uint16_t)age_s;
}

/** Encode a field whose age follows its presence in the latest report. */
static uint16_t field_age(const pd_printer_field_t *field)
{
    return field->state == PD_FIELD_FRESH ? wire_seconds(field->age_s) : 0xFFFF;
}

/** Match the Bambu parser's measured temperature range, excluding NaN and infinities. */
static bool valid_bed(float bed)
{
    return bed > -300 && bed < 3000;
}

/** Encode the observation separately from whether the latest report contained it. */
static uint16_t bed_age_at_report(const pd_printer_snapshot_t *snap, int64_t now_us, uint16_t report_age)
{
    if (report_age == 0xFFFF || snap->bed_received_us <= 0 || snap->bed_received_us > now_us ||
        !valid_bed(snap->bed) || (snap->bed_field.state != PD_FIELD_FRESH && snap->bed_field.state != PD_FIELD_MISSING)) {
        return 0xFFFF;
    }
    /* Subtract encoded lag after rounding so two partial seconds cannot postpone expiry. */
    int64_t observed = (now_us - snap->bed_received_us) / 1000000 + snap->bed_lag_s; /**< Total age in seconds. */
    return observed < report_age ? 0xFFFF : wire_seconds(observed - report_age);
}

/** Decodes one wire age into a presence field: 0xFFFF means missing, else fresh with the wire age. */
static void set_wire_age(pd_printer_field_t *field, uint16_t wire)
{
    if (wire == 0xFFFF) {
        field->state = PD_FIELD_MISSING;
        field->age_s = 0;
    } else {
        field->state = PD_FIELD_FRESH;
        field->age_s = wire;
    }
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
                       const pd_relay_rank_t *self, const pd_printer_snapshot_t *snap,
                       const pd_relay_elect_t *elect, int64_t now_us)
{
    /* A snapshot goes into the body; the other types have only the RSSI field, and a CLAIM the ELECT field, after the header. */
    bool with_snap = type == PD_RELAY_T_SNAPSHOT && snap != NULL;
    /* A CLAIM carries the ELECT field after the RSSI field. */
    bool with_elect = type == PD_RELAY_T_CLAIM;
    if (with_elect && elect == NULL) {
        return 0;
    }
    /* Length of the job name without its zero, at most 63. */
    size_t job_len = 0;
    if (with_snap) {
        while (job_len < sizeof(snap->job) - 1 && snap->job[job_len] != 0) {
            job_len++;
        }
    }
    /* A revision-4 sender includes the heater metadata field with the resolved material (amendment R1). */
    bool with_meta = with_snap && self->rev >= PD_RELAY_MATERIAL_MIN_REV;
    /* Length of the material string without its zero. */
    size_t mat_len = 0;
    if (with_meta) {
        while (mat_len < PD_MATERIAL_LEN - 1 && snap->material[mat_len] != 0) {
            mat_len++;
        }
    }
    /* An identified live warning adds its two HMS words. */
    bool with_warn = with_snap && snap->warning && snap->warning_code_valid;
    /* Length of the packet, and the write cursor. */
    size_t need = PD_RELAY_HDR_LEN + (with_snap ? SNAP_FIXED_LEN + job_len : RSSI_TLV_LEN) +
                  (with_elect ? ELECT_TLV_LEN : 0) + (with_meta ? 2 + MATERIAL_FIXED_LEN + mat_len : 0) +
                  (with_warn ? WARNING_TLV_LEN : 0);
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
        if (with_elect) {
            /* Flags and election RSSI of this CLAIM. */
            uint8_t flags = elect->incumbent ? PD_RELAY_ELECT_INCUMBENT : 0;
            int8_t score = elect->rssi;
            buf[o++] = PD_RELAY_TLV_ELECT;
            buf[o++] = 2;
            buf[o++] = flags;
            buf[o++] = (uint8_t)score;
        }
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
    uint16_t age = 0xFFFF; /**< Seconds since the last report, or unknown. */
    if (snap->last_report_us > 0) {
        age = now_us > snap->last_report_us ? wire_seconds((now_us - snap->last_report_us) / 1000000) : 0;
    }
    if (with_meta) {
        /* Flags, tray kind, AMS unit and slot, chamber temperature, and the four field ages. */
        uint8_t flags = 0;
        if (snap->chamber_valid) {
            flags |= PD_RELAY_MAT_CHAMBER;
        }
        if (snap->tray_kind != PD_TRAY_NONE) {
            flags |= PD_RELAY_MAT_TRAY;
        }
        if (mat_len > 0) {
            flags |= PD_RELAY_MAT_MATERIAL;
        }
        if (snap->external_spool) {
            flags |= PD_RELAY_MAT_EXTERNAL;
        }
        uint16_t bed_age = bed_age_at_report(snap, now_us, age); /**< Observation age for the second slot. */
        if (bed_age != 0xFFFF && snap->bed_field.state == PD_FIELD_MISSING) {
            flags |= PD_RELAY_MAT_BED_RETAINED;
        }
        int acht = snap->tray_ams;
        int sc = snap->tray_slot;
        buf[o++] = PD_RELAY_TLV_MATERIAL;
        buf[o++] = (uint8_t)(MATERIAL_FIXED_LEN + mat_len);
        buf[o++] = flags;
        buf[o++] = (uint8_t)snap->tray_kind;
        buf[o++] = (uint8_t)(acht >= -1 && acht <= 15 ? (int8_t)acht : (int8_t)-1);
        buf[o++] = (uint8_t)(sc >= -1 && sc <= 3 ? (int8_t)sc : (int8_t)-1);
        /* Chamber in deci-degrees, or the invalid marker. */
        int32_t dc = MATERIAL_DECI_INVALID;
        if (snap->chamber_valid && isfinite(snap->chamber_c)) {
            double scaled = (double)snap->chamber_c * 10.0 + (snap->chamber_c < 0 ? -0.5 : 0.5);
            if (scaled > 32766.0) {
                scaled = 32766.0;
            }
            if (scaled < -32767.0) {
                scaled = -32767.0;
            }
            dc = (int32_t)scaled;
        }
        put_u16(buf + o, (uint16_t)(int16_t)dc);
        o += 2;
        const uint16_t ages[4] = {field_age(&snap->phase_field), bed_age, field_age(&snap->tray_field),
                                  field_age(&snap->material_field)}; /**< Report-relative ages in wire order. */
        for (int i = 0; i < 4; i++) {
            put_u16(buf + o, ages[i]);
            o += 2;
        }
        memcpy(buf + o, snap->material, mat_len);
        o += mat_len;
    }
    if (with_warn) {
        buf[o++] = PD_RELAY_TLV_WARNING_CODE;
        buf[o++] = WARNING_TLV_LEN - 2;
        put_u32(buf + o, snap->warning_attr);
        put_u32(buf + o + 4, snap->warning_code);
        o += WARNING_TLV_LEN - 2;
    }
    put_tlv_u8(buf, &o, PD_RELAY_TLV_RSSI, (uint8_t)self->rssi);
    put_tlv_u16(buf, &o, 17, age);
    return o;
}

/** Fields that the header decoder reads from the body of a packet. */
typedef struct {
    int8_t rssi;         /**< Value of the first RSSI field, PD_RELAY_RSSI_UNKNOWN when missing or malformed. */
    bool rssi_seen;      /**< An RSSI field was found. */
    unsigned elect_n;    /**< Number of ELECT fields, valid or not. */
    bool elect_ok;       /**< Every ELECT field had length 2. */
    uint8_t elect[2];    /**< Flags byte and election RSSI of the last ELECT field with length 2. */
} body_fields_t;

/** Scans the body of a packet for the RSSI and ELECT fields. A field that runs past the end stops the scan. */
static void scan_body(const uint8_t *buf, size_t len, body_fields_t *out)
{
    /* Read cursor over the body. */
    size_t o = PD_RELAY_HDR_LEN;
    out->rssi = (int8_t)PD_RELAY_RSSI_UNKNOWN;
    out->rssi_seen = false;
    out->elect_n = 0;
    out->elect_ok = true;
    out->elect[0] = 0;
    out->elect[1] = 0;
    while (len - o >= 2) {
        /* Field id and value length. */
        uint8_t id = buf[o];
        uint8_t tl = buf[o + 1];
        if (len - o - 2 < tl) {
            break;
        }
        if (id == PD_RELAY_TLV_RSSI && !out->rssi_seen) {
            out->rssi_seen = true;
            out->rssi = tl == 1 ? (int8_t)buf[o + 2] : (int8_t)PD_RELAY_RSSI_UNKNOWN;
        } else if (id == PD_RELAY_TLV_ELECT) {
            out->elect_n++;
            if (tl == 2) {
                out->elect[0] = buf[o + 2];
                out->elect[1] = buf[o + 3];
            } else {
                out->elect_ok = false;
            }
        }
        o += 2u + tl;
    }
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
    /* Body fields: the RSSI and the ELECT field. */
    body_fields_t body;
    scan_body(buf, len, &body);
    out->type = (pd_relay_type_t)buf[6];
    out->from.rev = buf[5];
    out->from.rssi = body.rssi;
    memcpy(out->from.mac, buf + 31, sizeof(out->from.mac));
    out->elect.incumbent = false;
    out->elect.rssi = body.rssi;
    if (out->type == PD_RELAY_T_SNAPSHOT) {
        /* A SNAPSHOT is always incumbent evidence. */
        out->elect.incumbent = true;
    } else if (out->type == PD_RELAY_T_CLAIM && buf[5] >= ELECT_FIRST_REV) {
        /* A revision 3 CLAIM needs exactly one valid ELECT field. */
        if (body.elect_n != 1 || !body.elect_ok) {
            return false;
        }
        out->elect.incumbent = (body.elect[0] & PD_RELAY_ELECT_INCUMBENT) != 0;
        out->elect.rssi = (int8_t)body.elect[1];
    }
    memset(out->serial, 0, sizeof(out->serial));
    memcpy(out->serial, buf + 7, (size_t)(zero - (buf + 7)));
    return true;
}

bool pd_relay_decode_snapshot(const uint8_t *buf, size_t len, int64_t now_us, pd_printer_snapshot_t *out,
                              uint32_t *peer_job_gen)
{
    /* Snapshot that starts as "nothing known", the same as pd_bp_reset leaves it. */
    pd_printer_snapshot_t s;
    /* Without field 20 the heater metadata is unknown, never a default material. */
    pd_printer_snapshot_unknown(&s);
    /* Read cursor, the LINK flag, the AGE_S value, and the sender's job counter. */
    size_t o = PD_RELAY_HDR_LEN;
    bool have_link = false;
    bool retained_bed = false; /**< The bed age belongs to an earlier report in the same session. */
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
        case PD_RELAY_TLV_MATERIAL:
            /* Heater metadata of a revision-4 sender (contract 5.3). Absent flags keep the field unknown. */
            if (tl < MATERIAL_FIXED_LEN || tl > MATERIAL_FIXED_LEN + PD_MATERIAL_LEN - 1) {
                return false;
            }
            {
                uint8_t flags = v[0];
                uint8_t kind = v[1];
                int8_t ams = (int8_t)v[2];
                int8_t slot = (int8_t)v[3];
                int16_t dc = (int16_t)get_u16(v + 4);
                uint16_t ages[4];
                for (int i = 0; i < 4; i++) {
                    ages[i] = get_u16(v + 6 + 2 * i);
                }
                if (kind > (uint8_t)PD_TRAY_EXT || ams < -1 || ams > 15 || slot < -1 || slot > 3) {
                    return false;
                }
                if (flags & PD_RELAY_MAT_CHAMBER) {
                    if (dc != MATERIAL_DECI_INVALID) {
                        s.chamber_valid = true;
                        s.chamber_c = (float)dc / 10.0f;
                    }
                }
                if (flags & PD_RELAY_MAT_TRAY) {
                    s.tray_kind = (pd_tray_kind_t)kind;
                    s.tray_ams = ams;
                    s.tray_slot = slot;
                    set_wire_age(&s.tray_field, ages[2]);
                }
                if (flags & PD_RELAY_MAT_EXTERNAL) {
                    s.external_spool = true;
                    if (s.tray_kind == PD_TRAY_NONE) {
                        s.tray_kind = PD_TRAY_EXT;
                        s.tray_field.state = PD_FIELD_FRESH;
                    }
                }
                if (flags & PD_RELAY_MAT_MATERIAL) {
                    /* Material bytes follow the fixed part; a blank string is unknown. */
                    size_t ml = (size_t)tl - MATERIAL_FIXED_LEN;
                    bool blank = true;
                    for (size_t i = 0; i < ml; i++) {
                        if (v[MATERIAL_FIXED_LEN + i] != ' ' && v[MATERIAL_FIXED_LEN + i] != '\t') {
                            blank = false;
                        }
                    }
                    if (ml > 0 && !blank) {
                        memcpy(s.material, v + MATERIAL_FIXED_LEN, ml);
                        s.material[ml] = 0;
                        set_wire_age(&s.material_field, ages[3]);
                    }
                }
                set_wire_age(&s.phase_field, ages[0]);
                set_wire_age(&s.bed_field, ages[1]);
                retained_bed = (flags & PD_RELAY_MAT_BED_RETAINED) != 0;
            }
            break;
        case PD_RELAY_TLV_WARNING_CODE:
            /* A second field would leave two identifiers for one warning, so the packet is malformed. */
            if (tl != WARNING_TLV_LEN - 2 || s.warning_code_valid) {
                return false;
            }
            s.warning_attr = get_u32(v);
            s.warning_code = get_u32(v + 4);
            s.warning_code_valid = true;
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
    if (!s.warning) {
        /* An identifier without the warning flag names nothing. */
        s.warning_attr = 0;
        s.warning_code = 0;
        s.warning_code_valid = false;
    }
    if (age_s != 0xFFFF) {
        /* Report time from the age, kept above zero so it stays a valid time. */
        int64_t last = now_us - (int64_t)age_s * 1000000;
        s.last_report_us = last < 1 ? 1 : last;
        /*
         * Reconstruct each fresh field age from the sender age plus the transport time since its last report.
         * A field that is not fresh keeps age 0.
         */
        pd_printer_field_t *fields[4] = {&s.phase_field, &s.bed_field, &s.tray_field,
                                         &s.material_field}; /**< Decoded fields that take the transport age. */
        for (int i = 0; i < 4; i++) {
            if (fields[i]->state == PD_FIELD_FRESH) {
                fields[i]->age_s += age_s;
            }
        }
        if (s.bed_field.state == PD_FIELD_FRESH && valid_bed(s.bed)) {
            s.bed_received_us = now_us;
            s.bed_lag_s = s.bed_field.age_s;
        }
    }
    /* The public field describes the latest report, not the observation used by Auto. */
    if (retained_bed) {
        set_wire_age(&s.bed_field, 0xFFFF);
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

int pd_relay_incumbent_cmp(const pd_relay_rank_t *a, const pd_relay_rank_t *b)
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

/** Forgets every peer record, the frozen score, and the per-role timers. Health state stays. */
static void reset_election(pd_relay_logic_t *rl)
{
    rl->cand.valid = false;
    rl->inc.valid = false;
    rl->snap_valid = false;
    rl->heard_snap_us = 0;
    rl->elect_valid = false;
    rl->yield_pending = false;
    rl->unhealthy_since_us = 0;
    reset_relay_track(rl);
}

void pd_rl_config(pd_relay_logic_t *rl, bool active, const char *serial, bool clear_lock, int64_t now_us,
                  uint32_t jitter_us)
{
    rl->active = active;
    if (strcasecmp(rl->serial, serial) != 0) {
        /* Another printer: forget every peer, the score, and the health state, and start the role decision again. */
        snprintf(rl->serial, sizeof(rl->serial), "%s", serial);
        rl->auth_lock = false;
        reset_election(rl);
        rl->fail_count = 0;
        rl->holdoff_until_us = 0;
        rl->role = PD_RELAY_OFF;
        rl->role_since_us = now_us;
        rl->claim_sent_us = 0;
        rl->snap_sent_us = 0;
    }
    if (clear_lock) {
        rl->auth_lock = false;
        rl->fail_count = 0;
        rl->holdoff_until_us = 0;
    }
    if (!active) {
        if (rl->role != PD_RELAY_OFF) {
            rl->role = PD_RELAY_OFF;
            rl->role_since_us = now_us;
        }
        reset_election(rl);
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

/** Returns true when the peer record holds a sender heard within PD_RELAY_PEER_US. */
static bool peer_fresh(const pd_relay_peer_t *p, int64_t now_us)
{
    return p->valid && now_us - p->us <= PD_RELAY_PEER_US;
}

/** Returns the own rank for the candidate order, with the given election RSSI. */
static pd_relay_rank_t self_candidate_rank(const pd_relay_logic_t *rl, int8_t score)
{
    /* Own rank with the score in place of the current RSSI. */
    pd_relay_rank_t r = rl->self;
    r.rssi = score;
    return r;
}

/** Returns true when a fresh candidate beats a device with the given election RSSI by the candidate order. */
static bool candidate_beats(const pd_relay_logic_t *rl, int64_t now_us, int8_t score)
{
    /* Own rank with the score under test. */
    pd_relay_rank_t me = self_candidate_rank(rl, score);
    return peer_fresh(&rl->cand, now_us) && pd_relay_rank_cmp(&rl->cand.rank, &me) > 0;
}

/** Freezes the election RSSI to the current smoothed RSSI. */
static void freeze_score(pd_relay_logic_t *rl)
{
    rl->elect_rssi = rl->self.rssi;
    rl->elect_valid = true;
}

/** Restarts, keeps, or clears the hold timer from the current signal takeover conditions over the followed relay. */
static void update_hold(pd_relay_logic_t *rl, int64_t now_us)
{
    /* Roles that can still decide to claim, and the signal conditions of this sample. */
    bool deciding = rl->role == PD_RELAY_LISTEN || rl->role == PD_RELAY_CLAIM || rl->role == PD_RELAY_FOLLOW;
    bool margin = deciding && pd_rl_peer_alive(rl, now_us) && rl->self.rev == rl->snap_from.rev &&
                  rl->self.rssi != PD_RELAY_RSSI_UNKNOWN && rl->snap_from.rssi != PD_RELAY_RSSI_UNKNOWN &&
                  (int)rl->snap_from.rssi < PD_RELAY_WEAK_DBM &&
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
 * Returns true when this device may take the connection from the working relay it follows: same
 * revision, and the signal conditions held for PD_RELAY_RSSI_HOLD_US while the relay led for at
 * least PD_RELAY_MIN_LEAD_US. A different revision never takes over by signal.
 */
static bool may_take_over(const pd_relay_logic_t *rl, int64_t now_us)
{
    if (rl->self.rev != rl->snap_from.rev) {
        return false;
    }
    /* The relay led long enough, counted from its first SNAPSHOT. */
    bool led = rl->lead_valid && memcmp(rl->lead_mac, rl->snap_from.mac, sizeof(rl->lead_mac)) == 0 &&
               now_us - rl->lead_since_us >= PD_RELAY_MIN_LEAD_US;
    return led && rl->hold_since_us != 0 && now_us - rl->hold_since_us >= PD_RELAY_RSSI_HOLD_US;
}

/** Returns true when a signal takeover qualifies: a fresh working incumbent is followed and may_take_over() holds. */
static bool signal_takeover(const pd_relay_logic_t *rl, int64_t now_us)
{
    return pd_rl_peer_alive(rl, now_us) && peer_fresh(&rl->inc, now_us) && rl->inc.working && may_take_over(rl, now_us);
}

/**
 * Returns true when a DIRECT device with a working link has to yield its connection for signal: a
 * fresh same-revision candidate is at least PD_RELAY_RSSI_MARGIN_DB better, this device is below
 * PD_RELAY_WEAK_DBM, and it led for PD_RELAY_MIN_LEAD_US.
 */
static bool signal_yields(const pd_relay_logic_t *rl, int64_t now_us, bool working)
{
    return working && peer_fresh(&rl->cand, now_us) && rl->cand.rank.rev == rl->self.rev &&
           rl->cand.rssi != PD_RELAY_RSSI_UNKNOWN && rl->self.rssi != PD_RELAY_RSSI_UNKNOWN &&
           (int)rl->self.rssi < PD_RELAY_WEAK_DBM &&
           (int)rl->cand.rssi >= (int)rl->self.rssi + PD_RELAY_RSSI_MARGIN_DB &&
           now_us - rl->role_since_us >= PD_RELAY_MIN_LEAD_US;
}

/** Returns the unhealthy deadline after fail_count failures: PD_RELAY_UNHEALTHY_US doubled per failure, at most the maximum. */
static int64_t unhealthy_deadline_us(uint8_t fail_count)
{
    /* From the sixth failure on the doubled value is above the maximum, and the shift stays in range. */
    if (fail_count >= 6) {
        return PD_RELAY_UNHEALTHY_MAX_US;
    }
    /* Doubled deadline. */
    int64_t d = PD_RELAY_UNHEALTHY_US << fail_count;
    return d > PD_RELAY_UNHEALTHY_MAX_US ? PD_RELAY_UNHEALTHY_MAX_US : d;
}

/** Records one packet in a peer record: the same sender refreshes it, a better one or a stale record is replaced. */
static void record_peer(pd_relay_peer_t *p, const pd_relay_rank_t *rank, int8_t rssi, uint32_t ip, bool working,
                        int64_t now_us, bool better)
{
    /* The same device keeps its record, so a changed signal updates the stored values. */
    bool same = p->valid && memcmp(rank->mac, p->rank.mac, sizeof(p->rank.mac)) == 0;
    if (!p->valid || now_us - p->us > PD_RELAY_PEER_US || same || better) {
        p->valid = true;
        p->rank = *rank;
        p->rssi = rssi;
        p->ip = ip;
        p->us = now_us;
        p->working = working;
    }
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
        /* A SNAPSHOT is always incumbent evidence; a CLAIM is incumbent only when it says so. */
        bool incumbent = h->type == PD_RELAY_T_SNAPSHOT || h->elect.incumbent;
        /* Rank of the sender for the record: its election RSSI for a candidate. */
        pd_relay_rank_t rank = h->from;
        if (incumbent) {
            /* Every incumbent that beats this DIRECT device by order I counts, before any record filtering. */
            if (rl->role == PD_RELAY_DIRECT && pd_relay_incumbent_cmp(&h->from, &rl->self) > 0) {
                rl->yield_pending = true;
            }
            record_peer(&rl->inc, &rank, h->from.rssi, ip, h->type == PD_RELAY_T_SNAPSHOT, now_us,
                        pd_relay_incumbent_cmp(&rank, &rl->inc.rank) > 0);
        } else {
            rank.rssi = h->elect.rssi;
            record_peer(&rl->cand, &rank, h->from.rssi, ip, false, now_us,
                        pd_relay_rank_cmp(&rank, &rl->cand.rank) > 0);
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
            pd_relay_incumbent_cmp(&h->from, &rl->snap_from) <= 0) {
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
 * Runs the DIRECT rules in order: auth lock, a better incumbent, a qualified signal challenger,
 * and the unhealthy deadline. Moves the role to FOLLOW when one of them applies.
 */
static void direct_rules(pd_relay_logic_t *rl, int64_t now_us, pd_link_t own_link, bool working)
{
    /* Links that count as healthy: an established session, also while it waits for its first full report. */
    bool healthy = own_link == PD_LINK_LIVE || own_link == PD_LINK_WAITING;
    if (own_link == PD_LINK_AUTH_FAILED) {
        rl->auth_lock = true;
        rl->role = PD_RELAY_FOLLOW;
        return;
    }
    if (own_link == PD_LINK_LIVE) {
        rl->fail_count = 0;
    }
    if (rl->yield_pending) {
        rl->role = PD_RELAY_FOLLOW;
        return;
    }
    if (signal_yields(rl, now_us, working)) {
        freeze_score(rl);
        rl->role = PD_RELAY_FOLLOW;
        return;
    }
    if (healthy) {
        rl->unhealthy_since_us = 0;
    } else if (rl->unhealthy_since_us == 0) {
        rl->unhealthy_since_us = now_us;
    } else if (now_us - rl->unhealthy_since_us >= unhealthy_deadline_us(rl->fail_count)) {
        /* Withdraw: refresh the score, stay away from the claim for a while, and count the failure. */
        freeze_score(rl);
        rl->holdoff_until_us = now_us + PD_RELAY_HOLDOFF_US;
        if (rl->fail_count < UINT8_MAX) {
            rl->fail_count++;
        }
        rl->role = PD_RELAY_FOLLOW;
    }
}

pd_relay_send_t pd_rl_tick(pd_relay_logic_t *rl, int64_t now_us, pd_link_t own_link, bool snap_changed)
{
    /* Role before the rules, to detect a change. */
    pd_relay_role_t was = rl->role;
    if (rl->role == PD_RELAY_OFF) {
        return PD_RELAY_SEND_NONE;
    }
    update_hold(rl, now_us);
    /* Peer facts that every rule below uses. */
    bool inc_alive = peer_fresh(&rl->inc, now_us);
    bool takeover = signal_takeover(rl, now_us);
    bool holdoff = now_us < rl->holdoff_until_us;
    bool quiet = rl->heard_snap_us == 0 || now_us - rl->heard_snap_us >= PD_RELAY_QUIET_US;
    /* Own link works, so this device is a working relay in DIRECT. */
    bool working = own_link == PD_LINK_LIVE || own_link == PD_LINK_STALE || own_link == PD_LINK_OFFLINE;

    if (rl->role == PD_RELAY_LISTEN) {
        if (now_us >= rl->listen_until_us) {
            freeze_score(rl);
            /* Stand back for a lock, the hold-off, an incumbent that the signal does not displace, or a better candidate. */
            bool stand_back = rl->auth_lock || holdoff || (inc_alive && !takeover) ||
                              candidate_beats(rl, now_us, rl->elect_rssi);
            rl->role = stand_back ? PD_RELAY_FOLLOW : PD_RELAY_CLAIM;
        }
    } else if (rl->role == PD_RELAY_CLAIM) {
        bool stand_back = rl->auth_lock || (inc_alive && !takeover) || candidate_beats(rl, now_us, rl->elect_rssi);
        if (stand_back) {
            rl->role = PD_RELAY_FOLLOW;
        } else if (now_us - rl->role_since_us >= PD_RELAY_CLAIM_HOLD_US && quiet) {
            rl->role = PD_RELAY_DIRECT;
        }
    } else if (rl->role == PD_RELAY_DIRECT) {
        direct_rules(rl, now_us, own_link, working);
    } else if (rl->role == PD_RELAY_FOLLOW && !rl->auth_lock && !holdoff) {
        if (inc_alive) {
            /* Only a signal takeover claims against an incumbent, and only with the score of this moment. */
            if (takeover && !candidate_beats(rl, now_us, rl->self.rssi)) {
                freeze_score(rl);
                rl->role = PD_RELAY_CLAIM;
            }
        } else if (!candidate_beats(rl, now_us, rl->elect_rssi)) {
            rl->role = PD_RELAY_CLAIM;
        }
    }
    if (rl->role != was) {
        rl->role_since_us = now_us;
        rl->claim_sent_us = 0;
        rl->snap_sent_us = 0;
        rl->unhealthy_since_us = 0;
        rl->yield_pending = false;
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

void pd_rl_claim_elect(const pd_relay_logic_t *rl, pd_relay_elect_t *out)
{
    out->incumbent = rl->role == PD_RELAY_DIRECT;
    out->rssi = rl->elect_valid ? rl->elect_rssi : (int8_t)PD_RELAY_RSSI_UNKNOWN;
}

bool pd_rl_peer_alive(const pd_relay_logic_t *rl, int64_t now_us)
{
    return rl->snap_valid && now_us - rl->snap_us <= PD_RELAY_PEER_US;
}
