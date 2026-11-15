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

/** Reads the hms array and sets the HMS flags. A missing or non-array member keeps the flags. */
static void merge_hms(jparse_ctx_t *j, pd_bp_state_t *w)
{
    /* Element count of the array. */
    int n = 0;
    if (json_obj_get_array(j, "hms", &n) != OS_SUCCESS) {
        return;
    }
    /* New flags, built from the whole array. */
    bool err = false, warn = false;
    if (n > MAX_HMS) {
        n = MAX_HMS;
    }
    for (int i = 0; i < n; i++) {
        if (json_arr_get_object(j, (uint32_t)i) != OS_SUCCESS) {
            continue;
        }
        /* Raw HMS code. */
        double code = 0;
        if (get_num(j, "code", &code) == V_VALUE && code >= 0 && code <= 4294967295.0 && code == floor(code)) {
            /* Severity is code >> 16: 1 fatal, 2 serious, 3 common, 4 info. */
            uint32_t sev = (uint32_t)code >> 16;
            if (sev == 1 || sev == 2) {
                err = true;
            } else if (sev != 4) {
                warn = true;
            }
        }
        json_arr_leave_object(j);
    }
    json_obj_leave_array(j);
    w->hms_error = err;
    w->hms_warning = warn;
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
    st->snap.source = PD_SRC_NONE;
    st->snap.link = PD_LINK_OFF;
    st->snap.phase = PD_PHASE_UNKNOWN;
    st->snap.progress = -1;
    st->snap.fan = -1;
    st->snap.remaining_min = -1;
    st->snap.layer = -1;
    st->snap.total_layers = -1;
    st->snap.nozzle = NAN;
    st->snap.nozzle_target = NAN;
    st->snap.bed = NAN;
    st->snap.bed_target = NAN;
    st->snap.stage = -1;
}

void pd_bp_session_start(pd_bp_state_t *st, int64_t now_us)
{
    /* A trusted phase with a report younger than PD_STALE_S still describes the printer. A phase that is no
     * longer trusted stays untrusted, because a later delta without gcode_state does not confirm it. */
    bool recent = st->phase_fresh && st->snap.phase != PD_PHASE_UNKNOWN && st->snap.last_report_us > 0 &&
                  now_us - st->snap.last_report_us < (int64_t)PD_STALE_S * 1000000;

    st->phase_fresh = recent;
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
    /* Text of gcode_state. */
    char gs[24];
    /* Text of gcode_file and subtask_name. */
    char name[sizeof(w->gcode_file)];

    if (get_str(j, "gcode_state", gs, sizeof(gs)) == V_VALUE) {
        new_phase = pd_bp_phase_from_gcode_state(gs);
        reported = new_phase;
        /* Only RUNNING maps to printing, and that phase also covers the start G-code. */
        w->gcode_running = new_phase == PD_PHASE_PRINTING;
        if (new_phase != PD_PHASE_UNKNOWN) {
            /* This session has now reported a phase of its own. */
            w->phase_fresh = true;
        }
    }
    if (get_str(j, "gcode_file", name, sizeof(name)) == V_VALUE) {
        if (w->gcode_file[0] && name[0] && strcmp(w->gcode_file, name) != 0) {
            new_job = true;
        }
        copy_trunc(w->gcode_file, sizeof(w->gcode_file), name, strlen(name));
    }
    if (get_str(j, "subtask_name", name, sizeof(name)) == V_VALUE) {
        if (w->subtask[0] && name[0] && strcmp(w->subtask, name) != 0) {
            new_job = true;
        }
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
    merge_float(j, "bed_temper", &s->bed, &chg);
    merge_float(j, "bed_target_temper", &s->bed_target, &chg);
    merge_fan(j, &s->fan, &chg);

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

    merge_hms(j, w);
    if (s->error != (s->print_error != 0 || w->hms_error)) {
        s->error = !s->error;
        chg = true;
    }
    if (s->warning != w->hms_warning) {
        s->warning = w->hms_warning;
        chg = true;
    }

    /* Job name: subtask_name when set, else the file part of gcode_file. */
    const char *job = w->subtask;
    if (!job[0]) {
        job = strrchr(w->gcode_file, '/');
        job = job ? job + 1 : w->gcode_file;
    }
    set_s(s->job, sizeof(s->job), job, &chg);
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
            /* Working copy, so that the state stays whole until the merge ends. */
            pd_bp_state_t w = *st;
            bool chg = merge_print(&d.ctx, &w);
            *st = w;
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

/** Maps a phase wire name to a phase. Returns false for an unknown name. */
static bool phase_from_name(const char *s, pd_phase_t *out)
{
    /** Phase wire names in enum order. */
    static const char *const names[] = {"unknown", "idle", "preparing", "printing", "paused", "finished", "failed"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(s, names[i]) == 0) {
            *out = (pd_phase_t)i;
            return true;
        }
    }
    return false;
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
              get_str(&d.ctx, "phase", phase, sizeof(phase)) == V_VALUE && phase_from_name(phase, &in.phase) &&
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

bool pd_bp_apply_ha(pd_bp_state_t *st, const pd_ha_input_t *in)
{
    /* Snapshot inside the state. */
    pd_printer_snapshot_t *s = &st->snap;
    /* Change flag. */
    bool chg = false;
    if (pd_bp_phase_starts_job(s->phase, in->phase)) {
        s->job_gen++;
        chg = true;
    }
    if (s->phase != in->phase) {
        s->phase = in->phase;
        chg = true;
    }
    /* Narrow fields go through a wide temporary. */
    int32_t tmp = s->progress;
    set_i32(&tmp, in->progress, &chg);
    s->progress = (int8_t)tmp;
    set_i32(&s->remaining_min, in->remaining_min, &chg);
    tmp = s->stage;
    set_i32(&tmp, in->stage, &chg);
    s->stage = (int16_t)tmp;
    set_i32(&s->layer, -1, &chg);
    /* The HA input has no fan value, so the fan is unknown. */
    tmp = s->fan;
    set_i32(&tmp, -1, &chg);
    s->fan = (int8_t)tmp;
    set_i32(&s->total_layers, -1, &chg);
    set_f(&s->nozzle, NAN, &chg);
    set_f(&s->nozzle_target, NAN, &chg);
    set_f(&s->bed, NAN, &chg);
    set_f(&s->bed_target, NAN, &chg);
    if (s->error != in->error) {
        s->error = in->error;
        chg = true;
    }
    if (s->warning != in->warning) {
        s->warning = in->warning;
        chg = true;
    }
    if (s->print_error != 0) {
        s->print_error = 0;
        chg = true;
    }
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
    if (s->phase != in->phase) {
        s->phase = in->phase;
        chg = true;
    }
    /* Narrow fields go through a wide temporary. */
    int32_t tmp = s->progress;
    set_i32(&tmp, in->progress, &chg);
    s->progress = (int8_t)tmp;
    tmp = s->fan;
    set_i32(&tmp, in->fan, &chg);
    s->fan = (int8_t)tmp;
    set_i32(&s->remaining_min, in->remaining_min, &chg);
    set_i32(&s->layer, in->layer, &chg);
    set_i32(&s->total_layers, in->total_layers, &chg);
    set_f(&s->nozzle, in->nozzle, &chg);
    set_f(&s->nozzle_target, in->nozzle_target, &chg);
    set_f(&s->bed, in->bed, &chg);
    set_f(&s->bed_target, in->bed_target, &chg);
    tmp = s->stage;
    set_i32(&tmp, in->stage, &chg);
    s->stage = (int16_t)tmp;
    if (s->error != in->error) {
        s->error = in->error;
        chg = true;
    }
    if (s->warning != in->warning) {
        s->warning = in->warning;
        chg = true;
    }
    if (s->print_error != in->print_error) {
        s->print_error = in->print_error;
        chg = true;
    }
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
