/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure parsing for the printer module: Bambu report merge, HA input validator, SSDP parser.
 * No ESP-IDF includes except json_parser, so the host tests compile this file as it is.
 * Parser choice: espressif/json_parser 2.0.0 with a caller-supplied token buffer (static API).
 */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Same jsmn flags as json_parser.c. A private static copy lets doc_open count tokens before it allocates. */
#define JSMN_PARENT_LINKS
#define JSMN_STRICT
#define JSMN_STATIC
#include <jsmn.h>
#include "json_parser.h"
#include "pd_bambu_parse.h"

/** Most HMS entries read from one report. Later entries are ignored. */
#define MAX_HMS 32
/** Largest HA input document accepted, in bytes. */
#define MAX_HA_DOC 1024
/** Most tokens a HA input document may have. */
#define MAX_HA_TOKENS 64

/** Result of reading one JSON member. */
typedef enum {
    V_BAD = -2,    /**< The member has the wrong type or an unusable value. */
    V_NULL = -1,   /**< The member is null. */
    V_ABSENT = 0,  /**< The member does not exist. */
    V_VALUE = 1,   /**< The member holds a usable value. */
} vget_t;

/** An open JSON document with its heap token buffer. */
typedef struct {
    jparse_ctx_t ctx;  /**< json_parser context. */
    json_tok_t *toks;  /**< Token buffer, freed by doc_close. */
} doc_t;

/**
 * Opens a JSON document. Counts the tokens first, rejects a document above max_tokens or one that
 * is not valid JSON, then allocates exactly the counted number of tokens.
 */
static bool doc_open(doc_t *d, const char *js, size_t len, int max_tokens)
{
    /* Parser for the counting pass. A NULL token array makes jsmn only count. */
    jsmn_parser p;
    jsmn_init(&p);
    /* Token count of the whole document, or a jsmn error code. */
    int n = jsmn_parse(&p, js, len, NULL, 0);
    if (n <= 0 || n > max_tokens) {
        return false;
    }
    d->toks = malloc((size_t)n * sizeof(json_tok_t));
    if (!d->toks) {
        return false;
    }
    if (json_parse_start_static(&d->ctx, js, (int)len, d->toks, n) != OS_SUCCESS) {
        free(d->toks);
        d->toks = NULL;
        return false;
    }
    return true;
}

/** Closes a JSON document and frees its token buffer. */
static void doc_close(doc_t *d)
{
    json_parse_end_static(&d->ctx);
    free(d->toks);
    d->toks = NULL;
}

/** Reads a numeric member of the current object into *out. */
static vget_t get_num(jparse_ctx_t *j, const char *name, double *out)
{
    /* Token of the member value, or NULL when the member is absent. */
    json_tok_t *t = json_obj_get_val_tok(j, name, JSMN_UNDEFINED);
    if (!t) {
        return V_ABSENT;
    }
    if (t->type != JSMN_PRIMITIVE) {
        return V_BAD;
    }
    /* Text length of the primitive. */
    int n = t->end - t->start;
    /* Start of the primitive text inside the document. */
    const char *p = j->js + t->start;
    if (n == 4 && memcmp(p, "null", 4) == 0) {
        return V_NULL;
    }
    if (n <= 0 || n >= 32 || !(*p == '-' || (*p >= '0' && *p <= '9'))) {
        return V_BAD;
    }
    /* NUL-terminated copy for strtod. */
    char tmp[32];
    memcpy(tmp, p, (size_t)n);
    tmp[n] = '\0';
    /* End of the number text that strtod consumed. */
    char *end = NULL;
    /* Parsed value. */
    double v = strtod(tmp, &end);
    if (*end != '\0' || !isfinite(v)) {
        return V_BAD;
    }
    *out = v;
    return V_VALUE;
}

/** Reads a boolean member of the current object into *out. */
static vget_t get_bool(jparse_ctx_t *j, const char *name, bool *out)
{
    /* Token of the member value, or NULL when the member is absent. */
    json_tok_t *t = json_obj_get_val_tok(j, name, JSMN_UNDEFINED);
    if (!t) {
        return V_ABSENT;
    }
    if (t->type != JSMN_PRIMITIVE) {
        return V_BAD;
    }
    /* Text length of the primitive. */
    int n = t->end - t->start;
    /* Start of the primitive text inside the document. */
    const char *p = j->js + t->start;
    if (n == 4 && memcmp(p, "null", 4) == 0) {
        return V_NULL;
    }
    if (n == 4 && memcmp(p, "true", 4) == 0) {
        *out = true;
        return V_VALUE;
    }
    if (n == 5 && memcmp(p, "false", 5) == 0) {
        *out = false;
        return V_VALUE;
    }
    return V_BAD;
}

/** Copies src (srclen bytes) into dst of size bytes, cut at a UTF-8 boundary. */
static void copy_trunc(char *dst, size_t size, const char *src, size_t srclen)
{
    /* Number of bytes to copy. */
    size_t n = srclen;
    if (n > size - 1) {
        n = size - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/** Reads a string member of the current object into buf. A long value is cut to fit. */
static vget_t get_str(jparse_ctx_t *j, const char *name, char *buf, size_t size)
{
    /* Token of the member value, or NULL when the member is absent. */
    json_tok_t *t = json_obj_get_val_tok(j, name, JSMN_UNDEFINED);
    if (!t) {
        return V_ABSENT;
    }
    if (t->type == JSMN_PRIMITIVE) {
        /* Text length of the primitive. */
        int n = t->end - t->start;
        return (n == 4 && memcmp(j->js + t->start, "null", 4) == 0) ? V_NULL : V_BAD;
    }
    if (t->type != JSMN_STRING) {
        return V_BAD;
    }
    if (json_obj_get_string(j, name, buf, (int)size) == OS_SUCCESS) {
        return V_VALUE;
    }
    /* Too long to decode into buf: keep the raw start of the text. */
    copy_trunc(buf, size, j->js + t->start, (size_t)(t->end - t->start));
    return V_VALUE;
}

/** Sets an int32 field and records a change. */
static void set_i32(int32_t *dst, int32_t v, bool *chg)
{
    if (*dst != v) {
        *dst = v;
        *chg = true;
    }
}

/** Sets a float field and records a change. NAN equals NAN. */
static void set_f(float *dst, float v, bool *chg)
{
    if (!(isnan(*dst) && isnan(v)) && *dst != v) {
        *dst = v;
        *chg = true;
    }
}

/** Sets a string field and records a change. */
static void set_s(char *dst, size_t size, const char *v, bool *chg)
{
    if (strncmp(dst, v, size) != 0) {
        copy_trunc(dst, size, v, strlen(v));
        *chg = true;
    }
}

/** Copies one presence-and-age field and records a change. */
static void set_field(pd_printer_field_t *dst, const pd_printer_field_t *src, bool *chg)
{
    if (dst->state != src->state || dst->age_s != src->age_s) {
        *dst = *src;
        *chg = true;
    }
}

/** Merges an optional integer member in [lo, hi]. Null makes it -1. Other values are ignored. */
static void merge_int(jparse_ctx_t *j, const char *name, int32_t lo, int32_t hi, int32_t *dst, bool *chg)
{
    /* Parsed number. */
    double d = 0;
    /* Read result. */
    vget_t r = get_num(j, name, &d);
    if (r == V_NULL) {
        set_i32(dst, -1, chg);
    } else if (r == V_VALUE && d == floor(d) && d >= lo && d <= hi) {
        set_i32(dst, (int32_t)d, chg);
    }
}

/** Merges the cooling_fan_speed member, a string or a number on the 0..15 scale, into a percent. */
static void merge_fan(jparse_ctx_t *j, int8_t *dst, bool *chg)
{
    /* Token of the member value, or NULL when the member is absent. */
    json_tok_t *t = json_obj_get_val_tok(j, "cooling_fan_speed", JSMN_UNDEFINED);
    /* Parsed fan value on the 0..15 scale. */
    double d = 0;
    /* Text of a string value. */
    char text[16];
    /* End of the number text that strtod consumed. */
    char *end = NULL;
    /* Fan percent, 0..100. */
    int pct;

    if (!t) {
        return;
    }
    if (t->type == JSMN_STRING) {
        /* A string too long for the buffer is not a fan value. */
        if (t->end - t->start >= (int)sizeof(text) ||
            get_str(j, "cooling_fan_speed", text, sizeof(text)) != V_VALUE ||
            !(text[0] == '-' || (text[0] >= '0' && text[0] <= '9'))) {
            return;
        }
        d = strtod(text, &end);
        if (*end != '\0' || !isfinite(d)) {
            return;
        }
    } else if (get_num(j, "cooling_fan_speed", &d) != V_VALUE) {
        /* Null, a boolean, or any other non-number keeps the last known value. */
        return;
    }
    /* A value that is above the scale, or below zero, is clamped. */
    d = d * 100.0 / 15.0;
    if (d < 0.0) {
        d = 0.0;
    }
    if (d > 100.0) {
        d = 100.0;
    }
    pct = (int)(d + 0.5);
    if (*dst != pct) {
        *dst = (int8_t)pct;
        *chg = true;
    }
}

/** Merges an optional float member. Null makes it NAN. Other values are ignored. */
static void merge_float(jparse_ctx_t *j, const char *name, float *dst, bool *chg)
{
    /* Parsed number. */
    double d = 0;
    /* Read result. */
    vget_t r = get_num(j, name, &d);
    if (r == V_NULL) {
        set_f(dst, NAN, chg);
    } else if (r == V_VALUE && d > -300.0 && d < 3000.0) {
        set_f(dst, (float)d, chg);
    }
}

/** Sets the HMS identifier of the live warning. Without one, both words are zero. */
static void set_warning_code(pd_printer_snapshot_t *s, bool valid, uint32_t attr, uint32_t code, bool *chg)
{
    if (!valid) {
        attr = 0;
        code = 0;
    }
    if (s->warning_code_valid != valid || s->warning_attr != attr || s->warning_code != code) {
        s->warning_code_valid = valid;
        s->warning_attr = attr;
        s->warning_code = code;
        *chg = true;
    }
}

/** Returns true when d is a whole number in the uint32 range. */
static bool is_u32(double d)
{
    return d >= 0 && d <= 4294967295.0 && d == floor(d);
}

/**
 * Reads the hms array and sets the HMS flags and the identifier of the first warning that has both words. A
 * missing or non-array member keeps all of them.
 */
static void merge_hms(jparse_ctx_t *j, pd_bp_state_t *w, bool *chg)
{
    /* Element count of the array. */
    int n = 0;
    if (json_obj_get_array(j, "hms", &n) != OS_SUCCESS) {
        return;
    }
    /* New flags, built from the whole array. */
    bool err = false, warn = false;
    /* Words of the first identified warning. Both come from one entry. */
    bool id_valid = false;
    uint32_t id_attr = 0, id_code = 0;
    if (n > MAX_HMS) {
        n = MAX_HMS;
    }
    for (int i = 0; i < n; i++) {
        if (json_arr_get_object(j, (uint32_t)i) != OS_SUCCESS) {
            continue;
        }
        /* Raw HMS code. */
        double code = 0;
        if (get_num(j, "code", &code) == V_VALUE && is_u32(code)) {
            /* Severity is code >> 16: 1 fatal, 2 serious, 3 common, 4 info. */
            uint32_t sev = (uint32_t)code >> 16;
            if (sev == 1 || sev == 2) {
                err = true;
            } else if (sev != 4) {
                warn = true;
                /* Raw HMS attr of this entry. */
                double attr = 0;
                if (!id_valid && get_num(j, "attr", &attr) == V_VALUE && is_u32(attr)) {
                    id_valid = true;
                    id_attr = (uint32_t)attr;
                    id_code = (uint32_t)code;
                }
            }
        }
        json_arr_leave_object(j);
    }
    json_obj_leave_array(j);
    w->hms_error = err;
    w->hms_warning = warn;
    set_warning_code(&w->snap, id_valid, id_attr, id_code, chg);
}

/** Returns true when the token is the JSON null literal. */
static bool tok_is_null(jparse_ctx_t *j, const json_tok_t *t)
{
    return t->type == JSMN_PRIMITIVE && t->end - t->start == 4 && memcmp(j->js + t->start, "null", 4) == 0;
}

/**
 * Reads a member as an integer in [lo, hi]. Accepts a JSON number or a decimal string, the two documented
 * representations of tray and unit ids (contract 5.2).
 */
static vget_t get_int_like(jparse_ctx_t *j, const char *name, int lo, int hi, int *out)
{
    /* Token of the member value, or NULL when the member is absent. */
    json_tok_t *t = json_obj_get_val_tok(j, name, JSMN_UNDEFINED);
    if (!t) {
        return V_ABSENT;
    }
    if (tok_is_null(j, t)) {
        return V_NULL;
    }
    if (t->type == JSMN_PRIMITIVE) {
        /* Parsed number. */
        double d = 0;
        if (get_num(j, name, &d) != V_VALUE || d != floor(d) || d < lo || d > hi) {
            return V_BAD;
        }
        *out = (int)d;
        return V_VALUE;
    }
    if (t->type != JSMN_STRING) {
        return V_BAD;
    }
    /* Decimal text of a string member. */
    char text[12];
    if (get_str(j, name, text, sizeof(text)) != V_VALUE) {
        return V_BAD;
    }
    /* End of the decimal text that strtol consumed. */
    char *end = NULL;
    long v = strtol(text, &end, 10);
    if (text[0] == 0 || end == text || *end != 0 || v < lo || v > hi) {
        return V_BAD;
    }
    *out = (int)v;
    return V_VALUE;
}

/** Returns true when a material string is empty or holds only spaces. */
static bool material_blank(const char *s)
{
    for (; *s; s++) {
        if (*s != ' ' && *s != '\t') {
            return false;
        }
    }
    return true;
}

/**
 * Stores one cached tray material and records a change. An empty string clears the entry. A cleared entry of the
 * active AMS tray also clears the resolved material.
 */
static void set_tray_cache(pd_bp_state_t *w, int unit, int slot, const char *material, bool *chg)
{
    /* Cache entry under test. */
    pd_bp_tray_cache_t *e = &w->trays[unit][slot];
    /* New presence: a non-blank material string. */
    bool present = material != NULL && !material_blank(material);
    if (e->present != present) {
        e->present = present;
        *chg = true;
    }
    if (present) {
        set_s(e->material, sizeof(e->material), material, chg);
    } else if (e->material[0]) {
        e->material[0] = 0;
        *chg = true;
    }
    /* A refreshed entry of the active tray also refreshes the resolved material. */
    if (present && w->snap.tray_kind == PD_TRAY_AMS && w->snap.tray_ams == unit && w->snap.tray_slot == slot) {
        set_s(w->snap.material, sizeof(w->snap.material), material, chg);
        w->snap.material_field.state = PD_FIELD_FRESH;
        w->snap.material_field.age_s = 0;
    } else if (!present && w->snap.tray_kind == PD_TRAY_AMS && w->snap.tray_ams == unit &&
               w->snap.tray_slot == slot) {
        w->snap.material[0] = 0;
        w->snap.material_field.state = PD_FIELD_MISSING;
        w->snap.material_field.age_s = 0;
        *chg = true;
    }
}

/** Reads the ams array of one ams object into the cache. Missing members retain their prior entry. */
static void merge_ams_units(jparse_ctx_t *j, pd_bp_state_t *w, bool *chg)
{
    /* Element count of the ams array. */
    int n = 0;
    if (json_obj_get_array(j, "ams", &n) != OS_SUCCESS) {
        return;
    }
    if (n > 16) {
        n = 16;
    }
    for (int i = 0; i < n; i++) {
        if (json_arr_get_object(j, (uint32_t)i) != OS_SUCCESS) {
            continue;
        }
        /* Unit id. An unsupported or malformed id leaves the unit unknown, so its trays keep no new value. */
        int unit = -1;
        if (get_int_like(j, "id", 0, 15, &unit) == V_VALUE) {
            /* Element count of the tray array. */
            int tn = 0;
            if (json_obj_get_array(j, "tray", &tn) == OS_SUCCESS) {
                if (tn > 4) {
                    tn = 4;
                }
                for (int t = 0; t < tn; t++) {
                    if (json_arr_get_object(j, (uint32_t)t) != OS_SUCCESS) {
                        continue;
                    }
                    /* Tray id inside the unit. */
                    int slot = -1;
                    if (get_int_like(j, "id", 0, 3, &slot) == V_VALUE) {
                        /* Material of this tray. */
                        char material[PD_MATERIAL_LEN];
                        /* Read result of tray_type. */
                        vget_t r = get_str(j, "tray_type", material, sizeof(material));
                        if (r == V_VALUE) {
                            set_tray_cache(w, unit, slot, material, chg);
                        } else if (r == V_NULL) {
                            set_tray_cache(w, unit, slot, NULL, chg);
                        }
                        /* A malformed value or an absent member retains the prior entry. */
                    }
                    json_arr_leave_object(j);
                }
                json_obj_leave_array(j);
            }
        }
        json_arr_leave_object(j);
    }
    json_obj_leave_array(j);
}

/** Makes the external spool unknown: clears its presence, its material, and the active material. Sets *chg when the record was present. */
static void ext_unknown(pd_bp_state_t *w, bool *chg)
{
    if (w->ext_present) {
        w->ext_present = false;
        *chg = true;
    }
    w->ext_material[0] = 0;
    if (w->snap.tray_kind == PD_TRAY_EXT) {
        w->snap.material[0] = 0;
        w->snap.material_field.state = PD_FIELD_MISSING;
        w->snap.material_field.age_s = 0;
    }
}

/** Reads print.vt_tray into the external spool record. Null clears it. */
static void merge_external(jparse_ctx_t *j, pd_bp_state_t *w, bool *chg)
{
    /* Token of the member, or NULL when it is absent. */
    json_tok_t *t = json_obj_get_val_tok(j, "vt_tray", JSMN_UNDEFINED);
    if (!t) {
        return;
    }
    if (tok_is_null(j, t) || t->type != JSMN_OBJECT || json_obj_get_object(j, "vt_tray") != OS_SUCCESS) {
        /* Null or an ambiguous external-tray shape makes the external spool unknown. */
        ext_unknown(w, chg);
        return;
    }
    /* Optional id: when present it must be 254, the documented external id (contract 5.2). */
    int id = -1;
    vget_t ir = get_int_like(j, "id", 0, 255, &id);
    if (ir == V_VALUE && id != 254) {
        /* An ambiguous external-tray shape makes the external spool unknown. */
        ext_unknown(w, chg);
        json_obj_leave_object(j);
        return;
    }
    /* Material of the external spool. */
    char material[PD_MATERIAL_LEN];
    vget_t r = get_str(j, "tray_type", material, sizeof(material));
    if (r == V_VALUE) {
        /* New presence of the external record. */
        bool present = !material_blank(material);
        if (w->ext_present != present) {
            w->ext_present = present;
            *chg = true;
        }
        if (present) {
            set_s(w->ext_material, sizeof(w->ext_material), material, chg);
        } else if (w->ext_material[0]) {
            w->ext_material[0] = 0;
            *chg = true;
        }
        if (present && w->snap.tray_kind == PD_TRAY_EXT) {
            set_s(w->snap.material, sizeof(w->snap.material), material, chg);
            w->snap.material_field.state = PD_FIELD_FRESH;
            w->snap.material_field.age_s = 0;
        } else if (!present && w->snap.tray_kind == PD_TRAY_EXT) {
            /* A blank tray_type clears the active external material, the same as a null tray_type. */
            w->snap.material[0] = 0;
            w->snap.material_field.state = PD_FIELD_MISSING;
            w->snap.material_field.age_s = 0;
            *chg = true;
        }
    } else if (r == V_NULL) {
        ext_unknown(w, chg);
        *chg = true;
    }
    json_obj_leave_object(j);
}

/** Stores the resolved active tray fields and records changes. */
static void set_active(pd_printer_snapshot_t *s, pd_tray_kind_t kind, int ams, int slot, bool external,
                       const char *material, bool material_known, bool *chg)
{
    if (s->tray_kind != kind) {
        s->tray_kind = kind;
        *chg = true;
    }
    if (s->tray_ams != ams) {
        s->tray_ams = (int16_t)ams;
        *chg = true;
    }
    if (s->tray_slot != slot) {
        s->tray_slot = (int16_t)slot;
        *chg = true;
    }
    if (s->external_spool != external) {
        s->external_spool = external;
        *chg = true;
    }
    if (material_known) {
        set_s(s->material, sizeof(s->material), material, chg);
    } else if (s->material[0]) {
        s->material[0] = 0;
        *chg = true;
    }
    s->tray_field.state = PD_FIELD_FRESH;
    s->tray_field.age_s = 0;
    s->material_field.state = material_known ? PD_FIELD_FRESH : PD_FIELD_MISSING;
    s->material_field.age_s = 0;
}

/**
 * Merges print.ams.tray_now, the AMS tray cache, and print.vt_tray. Resolves the active tray to a material
 * string; an unresolved, unsupported, or unloaded id becomes unknown at once (contract 5.2).
 */
static void merge_material(jparse_ctx_t *j, pd_bp_state_t *w, bool *chg)
{
    /* Active tray id from this document, -1 when the document does not name one. */
    int tray_now = -1;
    /* True when the document carries tray_now in a valid or null/malformed form. */
    bool named = false;
    if (json_obj_get_object(j, "ams") == OS_SUCCESS) {
        /* Read result of tray_now. Null or malformed counts as unloaded. */
        vget_t r = get_int_like(j, "tray_now", 0, 255, &tray_now);
        if (r == V_VALUE) {
            named = true;
        } else if (r != V_ABSENT) {
            tray_now = 255;
            named = true;
        }
        merge_ams_units(j, w, chg);
        json_obj_leave_object(j);
    }
    merge_external(j, w, chg);

    if (!named) {
        /* A delta without tray_now keeps the active tray and its material. */
        return;
    }
    if (tray_now == 255) {
        /* Documented unloaded value: the active spool is unknown. */
        set_active(&w->snap, PD_TRAY_NONE, -1, -1, false, NULL, false, chg);
    } else if (tray_now == 254) {
        /* Documented external-spool value. */
        set_active(&w->snap, PD_TRAY_EXT, -1, -1, true, w->ext_material, w->ext_present, chg);
    } else if (tray_now >= 0 && tray_now <= 63) {
        /* AMS tray index: unit = index / 4, slot = index % 4. */
        int unit = tray_now / 4;
        int slot = tray_now % 4;
        pd_bp_tray_cache_t *e = &w->trays[unit][slot];
        set_active(&w->snap, PD_TRAY_AMS, unit, slot, false, e->material, e->present && e->material[0] != 0, chg);
    } else {
        /* An unsupported id is unknown, never the previously active tray. */
        set_active(&w->snap, PD_TRAY_NONE, -1, -1, false, NULL, false, chg);
    }
}

/** Merges the optional print.chamber_temper member. Null makes it unknown; absent keeps it. */
static void merge_chamber(jparse_ctx_t *j, pd_printer_snapshot_t *s, bool *chg)
{
    /* Parsed temperature. */
    double d = 0;
    /* Read result. */
    vget_t r = get_num(j, "chamber_temper", &d);
    if (r == V_NULL || r == V_BAD) {
        if (s->chamber_valid) {
            s->chamber_valid = false;
            *chg = true;
        }
        set_f(&s->chamber_c, NAN, chg);
    } else if (r == V_VALUE && isfinite(d) && d > -300.0 && d < 3000.0) {
        if (!s->chamber_valid) {
            s->chamber_valid = true;
            *chg = true;
        }
        set_f(&s->chamber_c, (float)d, chg);
    }
}

pd_phase_t pd_bp_phase_from_gcode_state(const char *s)
{
    /** Table row: gcode_state token and its phase. */
    static const struct {
        const char *token; /**< gcode_state text. */
        pd_phase_t phase;  /**< Normalized phase. */
    } map[] = {
        {"IDLE", PD_PHASE_IDLE},         {"SLICING", PD_PHASE_PREPARING}, {"DOWNLOAD", PD_PHASE_PREPARING},
        {"DOWNLOADING", PD_PHASE_PREPARING}, {"PREPARE", PD_PHASE_PREPARING}, {"RUNNING", PD_PHASE_PRINTING},
        {"PAUSE", PD_PHASE_PAUSED},      {"FINISH", PD_PHASE_FINISHED},   {"FAILED", PD_PHASE_FAILED},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcasecmp(s, map[i].token) == 0) {
            return map[i].phase;
        }
    }
    return PD_PHASE_UNKNOWN;
}

bool pd_bp_phase_starts_job(pd_phase_t from, pd_phase_t to)
{
    return (from == PD_PHASE_IDLE || from == PD_PHASE_FINISHED || from == PD_PHASE_FAILED) &&
           (to == PD_PHASE_PREPARING || to == PD_PHASE_PRINTING);
}

void pd_bp_reset(pd_bp_state_t *st)
{
    memset(st, 0, sizeof(*st));
    pd_printer_snapshot_unknown(&st->snap);
}

void pd_bp_session_start(pd_bp_state_t *st, int64_t now_us)
{
    /* A trusted phase with a report younger than PD_STALE_S still describes the printer. A phase that is no
     * longer trusted stays untrusted, because a later delta without gcode_state does not confirm it. */
    bool recent = st->phase_fresh && st->snap.phase != PD_PHASE_UNKNOWN && st->snap.last_report_us > 0 &&
                  now_us - st->snap.last_report_us < (int64_t)PD_STALE_S * 1000000;

    st->phase_fresh = recent;
    st->snap.bed_received_us = 0;
    st->snap.bed_lag_s = 0;
    if (st->snap.bed_field.state == PD_FIELD_FRESH) {
        st->snap.bed_field.state = PD_FIELD_UNCONFIRMED;
        st->snap.bed_field.age_s = 0;
    }
    /* A reconnect invalidates heat authorization until a report confirms the active tray and its material. */
    if (st->snap.tray_field.state == PD_FIELD_FRESH) {
        st->snap.tray_field.state = PD_FIELD_UNCONFIRMED;
    }
    if (st->snap.material_field.state == PD_FIELD_FRESH) {
        st->snap.material_field.state = PD_FIELD_UNCONFIRMED;
    }
}

pd_link_t pd_bp_link_after_report(const pd_bp_state_t *st, pd_link_t cur)
{
    return st->phase_fresh ? PD_LINK_LIVE : cur;
}

/** Clears the per-job values of a snapshot after a new job starts. */
static void clear_job_values(pd_printer_snapshot_t *s)
{
    s->progress = -1;
    s->remaining_min = -1;
    s->layer = -1;
    s->total_layers = -1;
}

/** Merges the members of the direct `print` object into w. Returns true when anything changed. */
static bool merge_print(jparse_ctx_t *j, pd_bp_state_t *w)
{
    /* Snapshot inside the working state. */
    pd_printer_snapshot_t *s = &w->snap;
    /* Change flag. */
    bool chg = false;
    /* Phase before and after this report. */
    pd_phase_t old_phase = s->phase, new_phase = s->phase;
    /* Phase of the last reported gcode_state, before the RUNNING refinement. Error recovery follows it. */
    pd_phase_t old_reported = w->gcode_running ? PD_PHASE_PRINTING : old_phase;
    /* Phase of the gcode_state in effect after this report. */
    pd_phase_t reported = old_reported;
    /* A new job starts with this report. */
    bool new_job = false;
    bool named = false; /**< This report supplies a job name or file, including an explicit empty value. */
    /* Text of gcode_state. */
    char gs[24];
    /* Text of gcode_file and subtask_name. */
    char name[sizeof(w->gcode_file)];

    /* Read result of gcode_state. */
    vget_t gs_r = get_str(j, "gcode_state", gs, sizeof(gs));
    if (gs_r == V_VALUE) {
        new_phase = pd_bp_phase_from_gcode_state(gs);
        reported = new_phase;
        /* Only RUNNING maps to printing, and that phase also covers the start G-code. */
        w->gcode_running = new_phase == PD_PHASE_PRINTING;
        s->phase_field.state = PD_FIELD_FRESH;
        s->phase_field.age_s = 0;
        if (new_phase != PD_PHASE_UNKNOWN) {
            /* This session has now reported a phase of its own. */
            w->phase_fresh = true;
        }
    }
    if (get_str(j, "gcode_file", name, sizeof(name)) == V_VALUE) {
        if (w->gcode_file[0] && name[0] && strcmp(w->gcode_file, name) != 0) {
            new_job = true;
        }
        named = true;
        copy_trunc(w->gcode_file, sizeof(w->gcode_file), name, strlen(name));
    }
    if (get_str(j, "subtask_name", name, sizeof(name)) == V_VALUE) {
        if (w->subtask[0] && name[0] && strcmp(w->subtask, name) != 0) {
            new_job = true;
        }
        named = true;
        copy_trunc(w->subtask, sizeof(w->subtask), name, strlen(name));
    }
    if (pd_bp_phase_starts_job(old_phase, new_phase)) {
        new_job = true;
    }
    if (new_job) {
        s->job_gen++;
        clear_job_values(s);
        chg = true;
    }

    /* Integer members use a wide temporary because the snapshot fields are narrower. */
    int32_t tmp = s->progress;
    merge_int(j, "mc_percent", 0, 100, &tmp, &chg);
    s->progress = (int8_t)tmp;
    merge_int(j, "mc_remaining_time", 0, 1000000, &s->remaining_min, &chg);
    merge_int(j, "layer_num", 0, 1000000, &s->layer, &chg);
    merge_int(j, "total_layer_num", 0, 1000000, &s->total_layers, &chg);
    tmp = s->stage;
    merge_int(j, "stg_cur", -1, 32767, &tmp, &chg);
    s->stage = (int16_t)tmp;
    merge_float(j, "nozzle_temper", &s->nozzle, &chg);
    merge_float(j, "nozzle_target_temper", &s->nozzle_target, &chg);
    /* The bed value and its freshness come from one parse. Traffic without bed_temper keeps the value but not its freshness. */
    {
        /* Parsed bed value. */
        double bed = 0;
        /* Read result. */
        vget_t br = get_num(j, "bed_temper", &bed);

        s->bed_field.age_s = 0;
        if (br == V_VALUE && bed > -300.0 && bed < 3000.0) {
            set_f(&s->bed, (float)bed, &chg);
            s->bed_field.state = PD_FIELD_FRESH;
        } else {
            /* Only null clears the retained value. Omitted and invalid readings do not renew it. */
            s->bed_field.state = PD_FIELD_MISSING;
            if (br == V_NULL) {
                set_f(&s->bed, NAN, &chg);
                s->bed_received_us = 0;
                s->bed_lag_s = 0;
            }
        }
    }
    merge_float(j, "bed_target_temper", &s->bed_target, &chg);
    merge_fan(j, &s->fan, &chg);
    /* AMS, external-spool, and chamber metadata (contract 5.2). */
    merge_material(j, w, &chg);
    merge_chamber(j, s, &chg);

    /* RUNNING at layer_num 0 is the start sequence: heating, homing, nozzle wipe, and leveling before layer 1. */
    if (w->gcode_running) {
        new_phase = s->layer == 0 ? PD_PHASE_PREPARING : PD_PHASE_PRINTING;
    }
    if (new_phase != old_phase) {
        s->phase = new_phase;
        chg = true;
    }

    /* print_error: a valid value replaces. An omitted code clears on a fresh active transition. */
    double pe = 0;
    bool have_pe = false;
    if (get_num(j, "print_error", &pe) == V_VALUE && pe >= 0 && pe <= 4294967295.0 && pe == floor(pe)) {
        have_pe = true;
        if (s->print_error != (uint32_t)pe) {
            s->print_error = (uint32_t)pe;
            chg = true;
        }
    }
    if (!have_pe && reported != old_reported && reported != PD_PHASE_UNKNOWN && reported != PD_PHASE_PAUSED &&
        reported != PD_PHASE_FAILED && s->print_error != 0) {
        s->print_error = 0;
        chg = true;
    }

    merge_hms(j, w, &chg);
    if (s->error != (s->print_error != 0 || w->hms_error)) {
        s->error = !s->error;
        chg = true;
    }
    if (s->warning != w->hms_warning) {
        s->warning = w->hms_warning;
        chg = true;
    }

    /* A nameless delta after takeover keeps the peer name until this session supplies one or a new job starts. */
    if (named || new_job) {
        const char *job = w->subtask; /**< Prefer the subtask name over the file name. */
        if (!job[0]) {
            job = strrchr(w->gcode_file, '/');
            job = job ? job + 1 : w->gcode_file;
        }
        set_s(s->job, sizeof(s->job), job, &chg);
    }
    return chg;
}

pd_bp_result_t pd_bp_merge(pd_bp_state_t *st, const char *json, size_t len, bool *changed)
{
    if (!st || !json || len == 0 || len > PD_BP_MAX_DOC) {
        return PD_BP_REJECTED;
    }
    /* Parsed document. */
    doc_t d;
    if (!doc_open(&d, json, len, PD_BP_MAX_TOKENS)) {
        return PD_BP_REJECTED;
    }
    /* Result of this call. */
    pd_bp_result_t res = PD_BP_IGNORED;
    if (json_obj_get_object(&d.ctx, "print") == OS_SUCCESS) {
        /* Text of the command member. Acks carry other commands than push_status. */
        char cmd[24];
        if (get_str(&d.ctx, "command", cmd, sizeof(cmd)) != V_VALUE || strcmp(cmd, "push_status") == 0) {
            /* merge_print never fails, so the state changes only on a MERGED result. The state is large
             * (the AMS cache is 16 x 4 entries), so it is merged in place and not copied onto the stack. */
            bool chg = merge_print(&d.ctx, st);
            if (changed) {
                *changed = chg;
            }
            res = PD_BP_MERGED;
        }
        json_obj_leave_object(&d.ctx);
    }
    doc_close(&d);
    return res;
}

/** Reads an optional integer member in [lo, hi] for HA input. Null or absent gives -1. */
static bool ha_opt_int(jparse_ctx_t *j, const char *name, double lo, double hi, int *out)
{
    /* Parsed number. */
    double d = 0;
    /* Read result. */
    vget_t r = get_num(j, name, &d);
    *out = -1;
    if (r == V_ABSENT || r == V_NULL) {
        return true;
    }
    if (r != V_VALUE || d != floor(d) || d < lo || d > hi) {
        return false;
    }
    *out = (int)d;
    return true;
}

bool pd_bp_parse_ha_input(const char *json, size_t len, pd_ha_input_t *out)
{
    if (!json || !out || len == 0 || len > MAX_HA_DOC) {
        return false;
    }
    /* Parsed document. */
    doc_t d;
    if (!doc_open(&d, json, len, MAX_HA_TOKENS)) {
        return false;
    }
    /* Candidate result, copied to out only when the whole document is valid. */
    pd_ha_input_t in = {0};
    /* Value reads. */
    double ver = 0;
    char phase[16];
    bool ok = get_num(&d.ctx, "version", &ver) == V_VALUE && ver == 1 &&
              get_bool(&d.ctx, "online", &in.online) == V_VALUE &&
              get_str(&d.ctx, "phase", phase, sizeof(phase)) == V_VALUE && pd_phase_from_name(phase, &in.phase) &&
              get_bool(&d.ctx, "error", &in.error) == V_VALUE &&
              get_bool(&d.ctx, "warning", &in.warning) == V_VALUE &&
              ha_opt_int(&d.ctx, "progress", 0, 100, &in.progress) &&
              ha_opt_int(&d.ctx, "remaining_min", 0, 1000000, &in.remaining_min) &&
              ha_opt_int(&d.ctx, "stage", 0, 32767, &in.stage);
    doc_close(&d);
    if (ok) {
        *out = in;
    }
    return ok;
}

/**
 * Copies one snapshot's scalar telemetry into the merge state: phase, progress, fan, remaining time, layers,
 * temperatures, stage, error flags, and print error. The HA input path and the relay peer path share it; both
 * pass -1 or NAN for values their source does not carry.
 */
static void copy_telemetry(pd_printer_snapshot_t *s, pd_phase_t phase, int progress, int fan,
                           int32_t remaining, int32_t layer, int32_t total, float nozzle, float nozzle_target,
                           float bed, float bed_target, int stage, bool error, bool warning, uint32_t print_error,
                           bool *chg)
{
    /* Narrow fields go through a wide temporary. */
    int32_t tmp = s->progress;

    if (s->phase != phase) {
        s->phase = phase;
        *chg = true;
    }
    set_i32(&tmp, progress, chg);
    s->progress = (int8_t)tmp;
    tmp = s->fan;
    set_i32(&tmp, fan, chg);
    s->fan = (int8_t)tmp;
    set_i32(&s->remaining_min, remaining, chg);
    set_i32(&s->layer, layer, chg);
    set_i32(&s->total_layers, total, chg);
    set_f(&s->nozzle, nozzle, chg);
    set_f(&s->nozzle_target, nozzle_target, chg);
    set_f(&s->bed, bed, chg);
    set_f(&s->bed_target, bed_target, chg);
    tmp = s->stage;
    set_i32(&tmp, stage, chg);
    s->stage = (int16_t)tmp;
    if (s->error != error) {
        s->error = error;
        *chg = true;
    }
    if (s->warning != warning) {
        s->warning = warning;
        *chg = true;
    }
    if (s->print_error != print_error) {
        s->print_error = print_error;
        *chg = true;
    }
}

bool pd_bp_apply_ha(pd_bp_state_t *st, const pd_ha_input_t *in)
{
    /* Snapshot inside the state. */
    pd_printer_snapshot_t *s = &st->snap;
    /* Change flag. */
    bool chg = false;
    /* Narrow tray fields go through a wide temporary. */
    int32_t tmp;
    if (pd_bp_phase_starts_job(s->phase, in->phase)) {
        s->job_gen++;
        chg = true;
    }
    /* The HA input has no fan, layer, total-layer, or temperature values, so those stay unknown. */
    copy_telemetry(s, in->phase, in->progress, -1, in->remaining_min, -1, -1, NAN, NAN, NAN, NAN, in->stage,
                   in->error, in->warning, 0, &chg);
    set_warning_code(s, false, 0, 0, &chg); /* HA reports only the warning flag. */
    /* HA carries no AMS, external-spool, or chamber data: the metadata becomes unknown. */
    if (s->tray_kind != PD_TRAY_NONE) {
        s->tray_kind = PD_TRAY_NONE;
        chg = true;
    }
    tmp = s->tray_ams;
    set_i32(&tmp, -1, &chg);
    s->tray_ams = (int16_t)tmp;
    tmp = s->tray_slot;
    set_i32(&tmp, -1, &chg);
    s->tray_slot = (int16_t)tmp;
    if (s->external_spool) {
        s->external_spool = false;
        chg = true;
    }
    set_s(s->material, sizeof(s->material), "", &chg);
    if (s->chamber_valid) {
        s->chamber_valid = false;
        chg = true;
    }
    set_f(&s->chamber_c, NAN, &chg);
    /* The HA input has no tray or material metadata, so those fields are missing. */
    pd_printer_field_t missing = {.state = PD_FIELD_MISSING, .age_s = 0};
    set_field(&s->tray_field, &missing, &chg);
    set_field(&s->material_field, &missing, &chg);
    set_s(s->job, sizeof(s->job), "", &chg);
    return chg;
}

bool pd_bp_apply_peer(pd_bp_state_t *st, const pd_printer_snapshot_t *in, bool new_job)
{
    /* Snapshot inside the state. */
    pd_printer_snapshot_t *s = &st->snap;
    /* Change flag; a new job always counts as a change. */
    bool chg = new_job;
    /* The peer phase replaces any gcode_state of an earlier direct session, so it no longer refines RUNNING. */
    st->gcode_running = false;
    /* The stored job names are from before the follow. Clearing them makes the first report after a takeover store
     * its names without counting a new job. */
    st->gcode_file[0] = 0;
    st->subtask[0] = 0;
    /* Tray contents may change while following. A later direct tray id cannot confirm a pre-follow material. */
    memset(st->trays, 0, sizeof(st->trays));
    st->ext_present = false;
    st->ext_material[0] = 0;
    /* The peer warning replaces the stored HMS warning, so a warning that cleared during the follow stays cleared. */
    st->hms_warning = in->warning;
    /* The peer error combines print_error and HMS. Only an error without print_error comes from HMS, so copying
     * error alone would keep it true after print_error clears. */
    st->hms_error = in->error && in->print_error == 0;
    /* The phase counts as trusted only while the relay's own link is live, so a takeover keeps only such a phase. */
    st->phase_fresh = in->link == PD_LINK_LIVE && in->phase != PD_PHASE_UNKNOWN;
    if (new_job) {
        /* Each device keeps its own job counter, so the sender's value is not copied. */
        s->job_gen++;
    }
    copy_telemetry(s, in->phase, in->progress, in->fan, in->remaining_min, in->layer, in->total_layers, in->nozzle,
                   in->nozzle_target, in->bed, in->bed_target, in->stage, in->error, in->warning, in->print_error,
                   &chg);
    set_warning_code(s, in->warning_code_valid, in->warning_attr, in->warning_code, &chg);
    /* Narrow tray fields go through a wide temporary. */
    int32_t tmp;
    /* Heater metadata of the relay packet (contract 5.3). Absent fields decode as unknown. */
    if (s->tray_kind != in->tray_kind) {
        s->tray_kind = in->tray_kind;
        chg = true;
    }
    tmp = s->tray_ams;
    set_i32(&tmp, in->tray_ams, &chg);
    s->tray_ams = (int16_t)tmp;
    tmp = s->tray_slot;
    set_i32(&tmp, in->tray_slot, &chg);
    s->tray_slot = (int16_t)tmp;
    set_s(s->material, sizeof(s->material), in->material, &chg);
    if (s->external_spool != in->external_spool) {
        s->external_spool = in->external_spool;
        chg = true;
    }
    if (s->chamber_valid != in->chamber_valid) {
        s->chamber_valid = in->chamber_valid;
        chg = true;
    }
    set_f(&s->chamber_c, in->chamber_c, &chg);
    set_field(&s->phase_field, &in->phase_field, &chg);
    set_field(&s->bed_field, &in->bed_field, &chg);
    set_field(&s->tray_field, &in->tray_field, &chg);
    set_field(&s->material_field, &in->material_field, &chg);
    set_s(s->job, sizeof(s->job), in->job, &chg);
    return chg;
}

/** Parses a dotted IPv4 address at the start of s, after an optional scheme. Returns false when invalid. */
static bool parse_ipv4(const char *s, char *out, size_t out_size)
{
    /* Skip a scheme such as "http://". */
    const char *p = strstr(s, "://");
    p = p ? p + 3 : s;
    /* Start of the address text. */
    const char *start = p;
    /* Octets completed so far, value of the octet being read, and its digit count. */
    int octets = 0, val = 0, digits = 0;
    while (1) {
        if (*p >= '0' && *p <= '9') {
            val = val * 10 + (*p - '0');
            if (++digits > 3 || val > 255) {
                return false;
            }
        } else {
            if (digits == 0) {
                return false;
            }
            octets++;
            digits = 0;
            val = 0;
            if (*p != '.') {
                break;
            }
        }
        p++;
    }
    if (octets != 4 || (size_t)(p - start) >= out_size) {
        return false;
    }
    memcpy(out, start, (size_t)(p - start));
    out[p - start] = '\0';
    return true;
}

/** Copies the USN value as a serial. Accepts "uuid:" prefix and "::suffix". */
static bool parse_serial(const char *s, char *out, size_t out_size)
{
    if (strncasecmp(s, "uuid:", 5) == 0) {
        s += 5;
    }
    /* Length of the serial text. */
    size_t n = 0;
    while (s[n] && !isspace((unsigned char)s[n]) && !(s[n] == ':' && s[n + 1] == ':')) {
        if (!isalnum((unsigned char)s[n]) && s[n] != '-' && s[n] != '_') {
            return false;
        }
        n++;
    }
    if (n == 0 || n >= out_size) {
        return false;
    }
    memcpy(out, s, n);
    out[n] = '\0';
    return true;
}

bool pd_bp_ssdp_parse(const char *msg, size_t len, pd_found_printer_t *out)
{
    if (!msg || !out || len == 0 || len > 2048) {
        return false;
    }
    /* Result being built. */
    pd_found_printer_t f;
    memset(&f, 0, sizeof(f));
    /* Header flags. */
    bool have_ip = false, have_sn = false, first = true, byebye = false;
    /* Cursor and end of the datagram. */
    const char *p = msg, *end = msg + len;
    while (p < end) {
        /* End of the current line. */
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        if (!eol) {
            eol = end;
        }
        /* Line length without a trailing CR. */
        size_t n = (size_t)(eol - p);
        if (n > 0 && p[n - 1] == '\r') {
            n--;
        }
        if (first) {
            first = false;
            if (!((n >= 6 && strncasecmp(p, "NOTIFY", 6) == 0) || (n >= 8 && strncasecmp(p, "HTTP/1.1", 8) == 0))) {
                return false;
            }
        } else {
            /* Colon between header name and value. */
            const char *colon = memchr(p, ':', n);
            if (colon) {
                /* Header name length, and value start and length with spaces trimmed. */
                size_t nl = (size_t)(colon - p);
                const char *v = colon + 1;
                size_t vl = n - nl - 1;
                while (vl > 0 && (*v == ' ' || *v == '\t')) {
                    v++;
                    vl--;
                }
                while (vl > 0 && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) {
                    vl--;
                }
                /* NUL-terminated copy of the value. */
                char val[96];
                copy_trunc(val, sizeof(val), v, vl);
                if (nl == 8 && strncasecmp(p, "Location", 8) == 0) {
                    have_ip = parse_ipv4(val, f.ip, sizeof(f.ip));
                } else if (nl == 3 && strncasecmp(p, "USN", 3) == 0) {
                    have_sn = parse_serial(val, f.serial, sizeof(f.serial));
                } else if (nl == 18 && strncasecmp(p, "DevModel.bambu.com", 18) == 0) {
                    copy_trunc(f.model, sizeof(f.model), val, strlen(val));
                } else if (nl == 17 && strncasecmp(p, "DevName.bambu.com", 17) == 0) {
                    copy_trunc(f.name, sizeof(f.name), val, strlen(val));
                } else if (nl == 3 && strncasecmp(p, "NTS", 3) == 0 && strcasecmp(val, "ssdp:byebye") == 0) {
                    byebye = true;
                }
            }
        }
        p = eol + 1;
    }
    if (!have_ip || !have_sn || byebye) {
        return false;
    }
    *out = f;
    return true;
}
