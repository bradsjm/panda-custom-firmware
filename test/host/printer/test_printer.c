/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests of pd_bambu_parse.c and the pd_printer.c link transitions: the report merge, the HA validator, the
 * SSDP parser, the AMS material cache, the fan level, and the Bambu and HA link states. Owner: printer.
 * Contract: pd_bambu_parse.h (system contract 5.2) and pd_printer.h. The parser paths in detail:
 * - The gcode_state table maps IDLE, SLICING, DOWNLOAD, DOWNLOADING, PREPARE, RUNNING, PAUSE, FINISH, and FAILED to
 *   those phases, and any other token or an empty token to unknown.
 * - The HA input needs version 1, boolean online, error, and warning, one of the seven phase wire names, and optional
 *   progress, remaining_min, and stage inside their ranges. A null or absent optional number is -1. The whole document
 *   is refused when a member is missing, mistyped, or out of range.
 * - The SSDP announcement needs a NOTIFY or HTTP/1.1 first line, an IPv4 Location, and a serial USN. Model and name are
 *   optional, and a byebye, an M-SEARCH, a bad address, or a missing USN is ignored.
 *
 * Contract for the report and the link: a report merges only into a status `print` object and keeps absent fields; a
 * document above 32768 bytes or 2048 tokens is refused as a whole; RUNNING at layer 0 is the start G-code; a live link
 * becomes stale after 60 s
 * without a report; a new session trusts a known phase only when its report is younger than 60 s; an AMS tray takes
 * its material from the report cache and is unknown, never the previous material, after a malformed id or a binding
 * change; a delta that blanks the active tray clears the material; the source selects one adapter, and ddp has no
 * printer link. Only a valid measured bed renews its timestamp. A takeover keeps the peer job name but discards
 * pre-follow tray and external spool caches.
 * Defect that makes the tests fail: a merge that clears absent fields, a delta that drops the phase or a live error,
 * a phase token mapped to the wrong phase or an unknown token accepted as a phase, a HA document with a wrong version,
 * missing member, or out-of-range number accepted with partial data, an SSDP byebye or M-SEARCH that adds a printer,
 * or an announcement with a bad address or no USN that is accepted, a fan level or an AMS tray resolved from the wrong
 * slot, a link that goes live without a phase or never goes stale,
 * a takeover that restores a stale error or material, drops a name, or counts a job, an unrelated delta that renews
 * bed freshness, a follower that loses a measurement or trusts one from another session, and an adapter that runs
 * while another source is selected.
 * Why no stronger test exists: the parser and the merge are pure and consume the recorded report fixtures, HA
 * documents, and SSDP datagrams; the real link tasks need MQTT and a printer on a network. This suite drives the real
 * pd_printer.c and the relay codec together, so an omitted bed crosses the wire before the follower applies it.
 * Only the clock, task and printer clients use stubs. The clock stub is a fake
 * clock that the stale test moves, so both stale paths (the snapshot read and the housekeeping task) are reached.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pd_bambu_parse.h"
#include "pd_relay.h"
#include "test_hooks.h"

#include "test.h"

#define CHECK_STR(a, b) do { g_checks++; if (strcmp((a), (b)) != 0) { g_fail++; printf("FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, (a), (b)); } } while (0)

static char *slurp(const char *name, size_t *len)
{
    char path[256];
    snprintf(path, sizeof path, "fixtures/%s", name);
    FILE *f = fopen(path, "rb");
    if (!f) { printf("cannot open %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) exit(2);
    b[n] = 0;
    /* Strip one trailing newline of hand-written JSON fixtures. */
    if (n > 0 && b[n - 1] == '\n' && name[strlen(name) - 1] == 'n') n--;
    fclose(f);
    *len = (size_t)n;
    return b;
}

static pd_bp_result_t merge(pd_bp_state_t *st, const char *name, bool *chg)
{
    size_t n;
    char *b = slurp(name, &n);
    bool c = false;
    pd_bp_result_t r = pd_bp_merge(st, b, n, &c);
    if (chg) *chg = c;
    free(b);
    return r;
}

static void merged(pd_bp_state_t *st, const char *name)
{
    bool c;
    pd_bp_result_t r = merge(st, name, &c);
    if (r != PD_BP_MERGED) printf("fixture %s result %d\n", name, r);
    CHECK(r == PD_BP_MERGED);
}

static void test_full_and_delta(void)
{
    pd_bp_state_t st;
    bool chg;
    pd_bp_reset(&st);
    CHECK(st.snap.phase == PD_PHASE_UNKNOWN && st.snap.progress == -1 && isnan(st.snap.nozzle) && st.snap.stage == -1);
    CHECK(merge(&st, "full_p1s.json", &chg) == PD_BP_MERGED && chg);
    pd_printer_snapshot_t *s = &st.snap;
    CHECK(s->phase == PD_PHASE_PRINTING);
    CHECK(s->progress == 47 && s->remaining_min == 83 && s->layer == 112 && s->total_layers == 240);
    CHECK(s->nozzle == 220.0f && s->nozzle_target == 220.0f && s->bed == 60.0f && s->bed_target == 60.0f);
    CHECK(s->stage == 0 && !s->error && !s->warning && s->print_error == 0);
    CHECK_STR(s->job, "gridfinity_3x2");
    CHECK(s->job_gen == 0); /* first report mid-print: no job start seen */
    /* The same document again changes nothing. */
    CHECK(merge(&st, "full_p1s.json", &chg) == PD_BP_MERGED && !chg);
    /* Delta: absent fields keep their value. */
    CHECK(merge(&st, "delta_progress.json", &chg) == PD_BP_MERGED && chg);
    CHECK(s->progress == 48 && s->remaining_min == 82 && s->layer == 113 && s->total_layers == 240);
    CHECK(s->nozzle == 220.0f && s->phase == PD_PHASE_PRINTING);
    CHECK(merge(&st, "delta_temps.json", &chg) == PD_BP_MERGED && chg);
    CHECK(fabsf(s->nozzle - 219.6f) < 0.01f && fabsf(s->bed - 59.8f) < 0.01f && s->bed_target == 0.0f);
    CHECK(s->progress == 48 && s->nozzle_target == 220.0f);
}

static void test_phase_map(void)
{
    CHECK(pd_bp_phase_from_gcode_state("IDLE") == PD_PHASE_IDLE);
    CHECK(pd_bp_phase_from_gcode_state("SLICING") == PD_PHASE_PREPARING);
    CHECK(pd_bp_phase_from_gcode_state("DOWNLOAD") == PD_PHASE_PREPARING);
    CHECK(pd_bp_phase_from_gcode_state("DOWNLOADING") == PD_PHASE_PREPARING);
    CHECK(pd_bp_phase_from_gcode_state("PREPARE") == PD_PHASE_PREPARING);
    CHECK(pd_bp_phase_from_gcode_state("RUNNING") == PD_PHASE_PRINTING);
    CHECK(pd_bp_phase_from_gcode_state("PAUSE") == PD_PHASE_PAUSED);
    CHECK(pd_bp_phase_from_gcode_state("FINISH") == PD_PHASE_FINISHED);
    CHECK(pd_bp_phase_from_gcode_state("FAILED") == PD_PHASE_FAILED);
    CHECK(pd_bp_phase_from_gcode_state("INIT") == PD_PHASE_UNKNOWN);
    CHECK(pd_bp_phase_from_gcode_state("OFFLINE") == PD_PHASE_UNKNOWN);
    CHECK(pd_bp_phase_from_gcode_state("WHATEVER") == PD_PHASE_UNKNOWN);
    CHECK(pd_bp_phase_from_gcode_state("") == PD_PHASE_UNKNOWN);
}

/* Merges one inline JSON report and expects it to be merged. */
static void merged_json(pd_bp_state_t *st, const char *j)
{
    CHECK(pd_bp_merge(st, j, strlen(j), NULL) == PD_BP_MERGED);
}

/*
 * Contract: Bambu RUNNING at layer_num 0 is the start G-code (heating, homing, leveling), so the shared phase is
 * preparing until layer 1, and implicit print_error recovery follows the reported gcode_state, not that refinement.
 * Fails if RUNNING at layer 0 shows printing, if a layer-only delta does not re-derive the phase, if the start
 * sequence counts as a second job, if a layer-only delta clears a live error, or if PREPARE to RUNNING no longer
 * clears an old error. test_phase_map covers only the token table; test_print_error never crosses this refinement.
 */
static void test_start_sequence(void)
{
    pd_bp_state_t st;
    uint32_t gen;
    pd_bp_reset(&st);
    /* Recorded P1S start: PREPARE carries the old job's layer, then RUNNING runs the start G-code at layer 0. */
    merged_json(&st, "{\"print\":{\"gcode_state\":\"IDLE\",\"stg_cur\":255,\"layer_num\":500}}");
    merged_json(&st, "{\"print\":{\"gcode_state\":\"PREPARE\",\"stg_cur\":77}}");
    gen = st.snap.job_gen;
    merged_json(&st, "{\"print\":{\"gcode_state\":\"RUNNING\",\"stg_cur\":255,\"layer_num\":0,\"mc_percent\":0}}");
    CHECK(st.snap.phase == PD_PHASE_PREPARING && st.snap.job_gen == gen);
    merged_json(&st, "{\"print\":{\"stg_cur\":2}}");
    CHECK(st.snap.phase == PD_PHASE_PREPARING);
    /* The first layer starts the print, in a delta without gcode_state. */
    merged_json(&st, "{\"print\":{\"stg_cur\":0,\"layer_num\":1,\"mc_percent\":1}}");
    CHECK(st.snap.phase == PD_PHASE_PRINTING && st.snap.job_gen == gen);
    /* A filament change after layer 1 stays printing. */
    merged_json(&st, "{\"print\":{\"stg_cur\":4,\"layer_num\":40}}");
    CHECK(st.snap.phase == PD_PHASE_PRINTING);
    /* A later gcode_state other than RUNNING ends the refinement. */
    merged_json(&st, "{\"print\":{\"gcode_state\":\"FINISH\",\"stg_cur\":255}}");
    merged_json(&st, "{\"print\":{\"layer_num\":0}}");
    CHECK(st.snap.phase == PD_PHASE_FINISHED);

    /* A layer-only delta keeps a live error; it is no protocol recovery. */
    pd_bp_reset(&st);
    merged_json(&st, "{\"print\":{\"gcode_state\":\"RUNNING\",\"layer_num\":0,\"print_error\":5}}");
    merged_json(&st, "{\"print\":{\"layer_num\":1}}");
    CHECK(st.snap.phase == PD_PHASE_PRINTING && st.snap.print_error == 5 && st.snap.error);
    /* PREPARE to RUNNING at layer 0 is a fresh transition, so it clears an omitted old error. */
    pd_bp_reset(&st);
    merged_json(&st, "{\"print\":{\"gcode_state\":\"PREPARE\",\"print_error\":5}}");
    merged_json(&st, "{\"print\":{\"gcode_state\":\"RUNNING\",\"layer_num\":0}}");
    CHECK(st.snap.phase == PD_PHASE_PREPARING && st.snap.print_error == 0 && !st.snap.error);
    /* A relay snapshot replaces a direct RUNNING, so the next direct RUNNING is a fresh recovery from its pause. */
    {
        pd_printer_snapshot_t peer;
        pd_bp_reset(&st);
        merged_json(&st, "{\"print\":{\"gcode_state\":\"RUNNING\",\"layer_num\":3}}");
        peer = st.snap;
        peer.phase = PD_PHASE_PAUSED;
        peer.print_error = 5;
        peer.error = true;
        pd_bp_apply_peer(&st, &peer, false);
        merged_json(&st, "{\"print\":{\"gcode_state\":\"RUNNING\",\"layer_num\":3}}");
        CHECK(st.snap.phase == PD_PHASE_PRINTING && st.snap.print_error == 0 && !st.snap.error);
    }
}

static void test_print_error(void)
{
    pd_bp_state_t st;
    pd_bp_reset(&st);
    merged(&st, "full_p1s.json");
    merged(&st, "error_pause.json");
    CHECK(st.snap.phase == PD_PHASE_PAUSED && st.snap.print_error == 83935249u && st.snap.error);
    /* A report that omits the code keeps it while paused. */
    merged(&st, "delta_progress.json");
    CHECK(st.snap.print_error == 83935249u && st.snap.error);
    /* FAILED keeps it too. */
    merged(&st, "state_failed.json");
    CHECK(st.snap.phase == PD_PHASE_FAILED && st.snap.print_error == 83935249u && st.snap.error);
    /* Explicit zero clears. */
    merged(&st, "error_clear.json");
    CHECK(st.snap.print_error == 0 && !st.snap.error);
    /* Transition to printing clears an old code that the report omits. */
    merged(&st, "error_pause.json");
    CHECK(st.snap.error);
    merged(&st, "state_running.json");
    CHECK(st.snap.phase == PD_PHASE_PRINTING && st.snap.print_error == 0 && !st.snap.error);
    /* Transition to idle clears. */
    merged(&st, "error_pause.json");
    merged(&st, "state_idle.json");
    CHECK(st.snap.print_error == 0 && !st.snap.error);
    /* Transition to finished clears. */
    merged(&st, "state_running.json");
    merged(&st, "error_pause.json");
    merged(&st, "state_finish.json");
    CHECK(st.snap.print_error == 0 && st.snap.phase == PD_PHASE_FINISHED);
    /* A code that arrives with the transition wins over the recovery rule. */
    merged(&st, "state_running.json");
    {
        const char *j = "{\"print\":{\"gcode_state\":\"PAUSE\",\"print_error\":5}}";
        CHECK(pd_bp_merge(&st, j, strlen(j), NULL) == PD_BP_MERGED);
        CHECK(st.snap.print_error == 5);
        j = "{\"print\":{\"gcode_state\":\"RUNNING\",\"print_error\":5}}";
        CHECK(pd_bp_merge(&st, j, strlen(j), NULL) == PD_BP_MERGED);
        CHECK(st.snap.print_error == 5 && st.snap.error);
    }
    /* The nested ams print_error (777) in the full report never counts. */
    pd_bp_reset(&st);
    merged(&st, "full_p1s.json");
    CHECK(st.snap.print_error == 0 && !st.snap.error);
}

static void test_hms(void)
{
    pd_bp_state_t st;
    pd_bp_reset(&st);
    merged(&st, "hms_fatal.json");
    CHECK(st.snap.error && !st.snap.warning);
    merged(&st, "hms_clear.json");
    CHECK(!st.snap.error && !st.snap.warning);
    merged(&st, "hms_serious.json");
    CHECK(st.snap.error && !st.snap.warning);
    merged(&st, "hms_common.json");
    CHECK(!st.snap.error && st.snap.warning);
    merged(&st, "hms_info.json");
    CHECK(!st.snap.error && !st.snap.warning);
    merged(&st, "hms_unknown.json");
    CHECK(!st.snap.error && st.snap.warning);
    merged(&st, "hms_mixed.json");
    CHECK(st.snap.error && st.snap.warning);
    /* hms [] clears HMS but print_error stays independent. */
    merged(&st, "error_pause.json");
    merged(&st, "hms_clear.json");
    CHECK(st.snap.error && st.snap.print_error != 0 && !st.snap.warning);
    merged(&st, "error_clear.json");
    CHECK(!st.snap.error);
    /* An hms-fatal report stays until cleared even when other deltas arrive. */
    merged(&st, "hms_fatal.json");
    merged(&st, "delta_progress.json");
    CHECK(st.snap.error);
    /* Full report has hms [] and clears it. */
    merged(&st, "full_p1s.json");
    CHECK(!st.snap.error);
}

/* Contract: docs/API.md printer.warning_code: the snapshot holds the attr and code words of the first warning entry
 * that has both, never words of two entries. A new code counts as a change while the flag stays set, a report without
 * hms keeps the pair, an empty array, Home Assistant, and a peer without a code clear it.
 * Defect: half a code, a code mixed from two entries, a stale code after the warning changed, or a new code that never
 * reaches the UI. No stronger test: test_hms checks the two flags only. */
static void test_warning_code(void)
{
    pd_bp_state_t st;
    bool chg = false;
    const char *j;
    pd_bp_reset(&st);
    merged(&st, "hms_common.json");
    CHECK(st.snap.warning_code_valid && st.snap.warning_attr == 0x0C000100u && st.snap.warning_code == 0x00030001u);
    /* Another warning without a flag transition is a change. The same report again is not. */
    j = "{\"print\":{\"hms\":[{\"attr\":0,\"code\":196610}]}}";
    CHECK(pd_bp_merge(&st, j, strlen(j), &chg) == PD_BP_MERGED && chg);
    CHECK(st.snap.warning_code_valid && st.snap.warning_attr == 0 && st.snap.warning_code == 196610);
    CHECK(pd_bp_merge(&st, j, strlen(j), &chg) == PD_BP_MERGED && !chg);
    /* A missing or non-array member keeps the pair. */
    merged(&st, "delta_progress.json");
    merged_json(&st, "{\"print\":{\"hms\":null}}");
    CHECK(st.snap.warning && st.snap.warning_code == 196610);
    /* The info and error entries give no identifier: the common entry in the middle does. */
    merged(&st, "hms_mixed.json");
    CHECK(st.snap.error && st.snap.warning_attr == 2 && st.snap.warning_code == 196609);
    /* Incomplete entries set the flag; the next complete one supplies both words. */
    merged_json(&st, "{\"print\":{\"hms\":[{\"code\":196609},{\"attr\":-1,\"code\":196610},{\"attr\":7,\"code\":196611}]}}");
    CHECK(st.snap.warning_attr == 7 && st.snap.warning_code == 196611);
    merged_json(&st, "{\"print\":{\"hms\":[{\"attr\":4294967296,\"code\":196609},{\"attr\":1.5,\"code\":196609}]}}");
    CHECK(st.snap.warning && !st.snap.warning_code_valid && st.snap.warning_attr == 0 && st.snap.warning_code == 0);
    merged_json(&st, "{\"print\":{\"hms\":[{\"attr\":4294967295,\"code\":4294967295}]}}");
    CHECK(st.snap.warning_attr == 4294967295u && st.snap.warning_code == 4294967295u);
    /* Of two complete warnings, the first one counts. */
    merged_json(&st, "{\"print\":{\"hms\":[{\"attr\":8,\"code\":196609},{\"attr\":9,\"code\":196610}]}}");
    CHECK(st.snap.warning_attr == 8 && st.snap.warning_code == 196609);
    merged(&st, "hms_clear.json");
    CHECK(!st.snap.warning && !st.snap.warning_code_valid && st.snap.warning_attr == 0 && st.snap.warning_code == 0);

    /* A peer replaces the code, including with none, and a later report without hms does not restore the old one. */
    merged(&st, "hms_common.json");
    pd_printer_snapshot_t peer = st.snap;
    peer.warning_attr = 5;
    peer.warning_code = 6;
    CHECK(pd_bp_apply_peer(&st, &peer, false));
    CHECK(st.snap.warning_attr == 5 && st.snap.warning_code == 6 && st.snap.warning_code_valid);
    peer.warning_code_valid = false;
    CHECK(pd_bp_apply_peer(&st, &peer, false));
    CHECK(st.snap.warning && !st.snap.warning_code_valid && st.snap.warning_code == 0);
    pd_bp_session_start(&st, 1000000);
    merged(&st, "delta_temps.json");
    CHECK(st.snap.warning && !st.snap.warning_code_valid);

    /* Home Assistant reports a warning without a code. */
    merged(&st, "hms_common.json");
    pd_ha_input_t in = {.online = true, .phase = PD_PHASE_IDLE, .progress = -1, .remaining_min = -1, .stage = -1, .warning = true};
    CHECK(pd_bp_apply_ha(&st, &in));
    CHECK(st.snap.warning && !st.snap.warning_code_valid && st.snap.warning_attr == 0);
}

static void test_finish_and_jobs(void)
{
    pd_bp_state_t st;
    pd_bp_reset(&st);
    merged(&st, "full_p1s.json");
    uint32_t g0 = st.snap.job_gen;
    merged(&st, "state_finish.json");
    CHECK(st.snap.phase == PD_PHASE_FINISHED && st.snap.progress == 100 && st.snap.remaining_min == 0);
    CHECK(st.snap.job_gen == g0);
    /* New file name: job_gen + 1 and progress cleared. The report has no progress fields. */
    merged(&st, "new_job_file.json");
    CHECK(st.snap.job_gen == g0 + 1);
    CHECK(st.snap.progress == -1 && st.snap.remaining_min == -1 && st.snap.layer == -1 && st.snap.total_layers == -1);
    CHECK_STR(st.snap.job, "benchy");
    CHECK(st.snap.phase == PD_PHASE_FINISHED);
    /* The transition from finished to preparing is also a new job, once per report. */
    merged(&st, "same_job_start.json");
    CHECK(st.snap.job_gen == g0 + 2 && st.snap.phase == PD_PHASE_PREPARING);
    /* Preparing to printing is not a new job. */
    merged(&st, "state_running.json");
    CHECK(st.snap.job_gen == g0 + 2);
    /* Same values again: no new job. */
    merged(&st, "new_job_file.json");
    CHECK(st.snap.job_gen == g0 + 2);
    /* Pause and resume are not a new job and keep progress. */
    merged(&st, "delta_progress.json");
    {
        const char *j = "{\"print\":{\"gcode_state\":\"PAUSE\"}}";
        CHECK(pd_bp_merge(&st, j, strlen(j), NULL) == PD_BP_MERGED);
        CHECK(st.snap.phase == PD_PHASE_PAUSED && st.snap.progress == 48);
    }
    merged(&st, "state_running.json");
    CHECK(st.snap.job_gen == g0 + 2 && st.snap.progress == 48);
    /* File name change and finish-to-prepare in one report counts once, and the report's own values apply. */
    merged(&st, "state_finish.json");
    merged(&st, "new_job_prepare.json");
    CHECK(st.snap.job_gen == g0 + 3);
    CHECK(st.snap.progress == 0 && st.snap.layer == 0 && st.snap.total_layers == 180);
    /* Failed to running starts a job too. */
    merged(&st, "state_failed.json");
    merged(&st, "state_running.json");
    CHECK(st.snap.job_gen == g0 + 4);
    /* Idle to printing. */
    merged(&st, "state_idle.json");
    merged(&st, "state_running.json");
    CHECK(st.snap.job_gen == g0 + 5);
    /* Job name falls back to the file part of gcode_file. */
    {
        pd_bp_state_t s2;
        const char *j = "{\"print\":{\"gcode_file\":\"/data/Metadata/plate_3.gcode\"}}";
        pd_bp_reset(&s2);
        CHECK(pd_bp_merge(&s2, j, strlen(j), NULL) == PD_BP_MERGED);
        CHECK_STR(s2.snap.job, "plate_3.gcode");
    }
    CHECK(pd_bp_phase_starts_job(PD_PHASE_IDLE, PD_PHASE_PRINTING));
    CHECK(!pd_bp_phase_starts_job(PD_PHASE_UNKNOWN, PD_PHASE_PRINTING));
    CHECK(!pd_bp_phase_starts_job(PD_PHASE_PAUSED, PD_PHASE_PRINTING));
}

static void test_nulls_and_types(void)
{
    pd_bp_state_t st;
    pd_bp_reset(&st);
    merged(&st, "full_p1s.json");
    merged(&st, "error_pause.json");
    merged(&st, "hms_fatal.json");
    /* Wrong types and out of range values change nothing. */
    pd_bp_state_t before = st;
    bool chg = true;
    CHECK(merge(&st, "wrong_types.json", &chg) == PD_BP_MERGED);
    CHECK(!chg);
    CHECK(memcmp(&st, &before, sizeof st) == 0);
    chg = true;
    CHECK(merge(&st, "out_of_range.json", &chg) == PD_BP_MERGED);
    CHECK(!chg);
    CHECK(memcmp(&st, &before, sizeof st) == 0);
    /* Nulls make optional values unknown. phase, print_error, hms and name ignore null. */
    CHECK(merge(&st, "nulls.json", &chg) == PD_BP_MERGED && chg);
    CHECK(st.snap.progress == -1 && st.snap.remaining_min == -1 && st.snap.layer == -1 && st.snap.total_layers == -1);
    CHECK(isnan(st.snap.nozzle) && isnan(st.snap.nozzle_target) && isnan(st.snap.bed) && isnan(st.snap.bed_target));
    CHECK(st.snap.stage == -1);
    CHECK(st.snap.phase == PD_PHASE_PAUSED && st.snap.print_error == 83935249u && st.snap.error);
    CHECK_STR(st.snap.job, "gridfinity_3x2");
    /* Null again: no change. */
    CHECK(merge(&st, "nulls.json", &chg) == PD_BP_MERGED && !chg);
}

/* Contract: pd_bambu_parse.h report limits. Defect: a document above the byte limit or the token cap is merged
 * instead of refused, so one large report overruns the fixed buffers. No stronger test: no other case sends a
 * document at the size and token limits. The size inputs are the literal 32769 and 32768, so a changed limit fails
 * here. */
static void test_reject_ignore(void)
{
    pd_bp_state_t st, before;
    pd_bp_reset(&st);
    merged(&st, "full_p1s.json");
    before = st;
    CHECK(merge(&st, "ack.json", NULL) == PD_BP_IGNORED);
    CHECK(merge(&st, "not_print.json", NULL) == PD_BP_IGNORED);
    CHECK(merge(&st, "nested_print.json", NULL) == PD_BP_IGNORED);
    CHECK(merge(&st, "malformed.json", NULL) == PD_BP_REJECTED);
    CHECK(memcmp(&st, &before, sizeof st) == 0);
    CHECK(pd_bp_merge(&st, "", 0, NULL) == PD_BP_REJECTED);
    CHECK(pd_bp_merge(&st, "[1,2]", 5, NULL) == PD_BP_IGNORED);
    CHECK(pd_bp_merge(&st, "null", 4, NULL) == PD_BP_IGNORED);
    CHECK(pd_bp_merge(&st, "not json", 8, NULL) == PD_BP_REJECTED);

    /* Oversized document: valid JSON padded above the 32768-byte limit is rejected as a whole. */
    size_t big = 32769;
    char *b = malloc(big + 1);
    memset(b, ' ', big);
    const char *head = "{\"print\":{\"gcode_state\":\"IDLE\"}}";
    memcpy(b, head, strlen(head));
    b[big] = 0;
    CHECK(pd_bp_merge(&st, b, big, NULL) == PD_BP_REJECTED);
    CHECK(memcmp(&st, &before, sizeof st) == 0);
    /* The same padded document at exactly 32768 bytes is accepted. */
    CHECK(pd_bp_merge(&st, b, 32768, NULL) == PD_BP_MERGED);
    CHECK(st.snap.phase == PD_PHASE_IDLE);
    free(b);

    /* Token-heavy document: more than 2048 tokens is rejected. */
    char *t = malloc(20000);
    size_t n = (size_t)sprintf(t, "{\"print\":{\"gcode_state\":\"RUNNING\",\"x\":[");
    for (int i = 0; i < 3000; i++) n += (size_t)sprintf(t + n, i ? ",1" : "1");
    n += (size_t)sprintf(t + n, "]}}");
    before = st;
    CHECK(pd_bp_merge(&st, t, n, NULL) == PD_BP_REJECTED);
    CHECK(memcmp(&st, &before, sizeof st) == 0);
    /* The cap is exact: 7 fixed tokens plus the array elements. 2048 tokens pass, 2049 fail. */
    for (int cnt = 2041; cnt <= 2042; cnt++) {
        n = (size_t)sprintf(t, "{\"print\":{\"gcode_state\":\"RUNNING\",\"x\":[");
        for (int i = 0; i < cnt; i++) n += (size_t)sprintf(t + n, i ? ",1" : "1");
        n += (size_t)sprintf(t + n, "]}}");
        CHECK(pd_bp_merge(&st, t, n, NULL) == (cnt == 2041 ? PD_BP_MERGED : PD_BP_REJECTED));
    }
    free(t);
}

/* Contract: pd_bambu_parse.h session freshness. Defect: a new session trusts an unknown phase or a phase whose
 * report is stale, or drops a phase it should trust, so the link goes live without a state or waits after a
 * reconnect. No stronger test: the relay cases stub the printer module. The ages are the literal 60000000 and
 * 61000000 us, so a changed stale age fails here. */
static void test_session_phase(void)
{
    pd_bp_state_t st;
    pd_bp_reset(&st);
    CHECK(!st.phase_fresh);
    /* A delta before any phase merges but does not make the link live. */
    merged(&st, "delta_progress.json");
    CHECK(!st.phase_fresh && pd_bp_link_after_report(&st, PD_LINK_CONNECTING) == PD_LINK_CONNECTING);
    /* The first report with a gcode_state gives the session a phase. */
    merged(&st, "error_pause.json");
    CHECK(st.phase_fresh && st.snap.phase == PD_PHASE_PAUSED && st.snap.error);
    CHECK(pd_bp_link_after_report(&st, PD_LINK_CONNECTING) == PD_LINK_LIVE);
    /* A new session keeps the last-known values but drops the freshness. */
    pd_bp_session_start(&st, 0);
    CHECK(!st.phase_fresh && st.snap.phase == PD_PHASE_PAUSED && st.snap.error);
    merged(&st, "delta_temps.json");
    CHECK(!st.phase_fresh && st.snap.phase == PD_PHASE_PAUSED && st.snap.error);
    CHECK(pd_bp_link_after_report(&st, PD_LINK_CONNECTING) == PD_LINK_CONNECTING);
    CHECK(pd_bp_link_after_report(&st, PD_LINK_STALE) == PD_LINK_STALE);
    /* An unknown gcode_state is not a valid phase. */
    {
        const char *j = "{\"print\":{\"command\":\"push_status\",\"gcode_state\":\"INIT\"}}";
        CHECK(pd_bp_merge(&st, j, strlen(j), NULL) == PD_BP_MERGED);
        CHECK(!st.phase_fresh);
    }
    /* A report with a valid gcode_state makes the new session live. */
    merged(&st, "state_idle.json");
    CHECK(st.phase_fresh && st.snap.phase == PD_PHASE_IDLE);
    CHECK(pd_bp_link_after_report(&st, PD_LINK_STALE) == PD_LINK_LIVE);
    /* An ack does not touch the freshness. */
    pd_bp_session_start(&st, 0);
    CHECK(merge(&st, "ack.json", NULL) == PD_BP_IGNORED && !st.phase_fresh);
    /*
     * Contract: a new session keeps the phase fresh only when it is already trusted (own gcode_state or a live
     * relay snapshot), known, and backed by a report younger than PD_STALE_S. Defect: a relay takeover or short
     * reconnect otherwise waits up to 5 min for a pushall, and a too-wide rule makes an untrusted phase look live
     * after a delta without gcode_state. No other test covers it: the relay tests stub the printer module, and
     * the session test above only checks a state without a report time.
     */
    /* A trusted phase with a recent report survives a reconnect. */
    merged(&st, "state_idle.json");
    CHECK(st.phase_fresh);
    st.snap.phase = PD_PHASE_IDLE;
    st.snap.last_report_us = 1000000;
    /* 60000000 us: 59 s after the report, so the phase is still trusted. */
    pd_bp_session_start(&st, 60000000);
    CHECK(st.phase_fresh);
    CHECK(pd_bp_link_after_report(&st, PD_LINK_CONNECTING) == PD_LINK_LIVE);
    /* 61000000 us: 60 s after the report, at the stale age, drops the trust. */
    pd_bp_session_start(&st, 61000000);
    CHECK(!st.phase_fresh);
    /* Untrusted phase, then a delta without gcode_state refreshes the report time: a reconnect stays untrusted. */
    merged(&st, "delta_temps.json");
    st.snap.last_report_us = 3000000;
    pd_bp_session_start(&st, 4000000);
    CHECK(!st.phase_fresh);
    merged(&st, "delta_temps.json");
    CHECK(pd_bp_link_after_report(&st, PD_LINK_CONNECTING) == PD_LINK_CONNECTING);
    /* An unknown phase or a missing report time is never trusted. */
    st.phase_fresh = true;
    st.snap.phase = PD_PHASE_UNKNOWN;
    pd_bp_session_start(&st, 2000000);
    CHECK(!st.phase_fresh);
    st.phase_fresh = true;
    st.snap.phase = PD_PHASE_IDLE;
    st.snap.last_report_us = 0;
    pd_bp_session_start(&st, 2000000);
    CHECK(!st.phase_fresh);
    /* A takeover keeps the phase of a live relay, and not the phase of a relay that is still waiting. */
    {
        pd_printer_snapshot_t peer = st.snap;
        peer.phase = PD_PHASE_PRINTING;
        peer.link = PD_LINK_LIVE;
        peer.last_report_us = 5000000;
        pd_bp_apply_peer(&st, &peer, false);
        st.snap.last_report_us = peer.last_report_us;
        CHECK(st.phase_fresh && st.snap.phase == PD_PHASE_PRINTING);
        pd_bp_session_start(&st, 6000000);
        CHECK(st.phase_fresh);
        peer.link = PD_LINK_WAITING;
        pd_bp_apply_peer(&st, &peer, false);
        pd_bp_session_start(&st, 6000000);
        CHECK(!st.phase_fresh);
    }
}

/* Contract: a takeover after a follow restores no stale HMS error and counts no new job for the first named report.
 * Defect: pd_bp_apply_peer kept hms_error, hms_warning and the old job names, so a partial report restored the
 * error and a full report raised job_gen. No stronger test covers it: the other apply_peer tests check only phase. */
static void test_peer_takeover_state(void)
{
    pd_bp_state_t st;
    pd_bp_reset(&st);
    merged(&st, "new_job_file.json");
    merged(&st, "hms_fatal.json");
    CHECK(st.snap.error);
    pd_printer_snapshot_t peer = st.snap;
    peer.error = false;
    peer.warning = false;
    peer.print_error = 0;
    peer.link = PD_LINK_LIVE;
    peer.phase = PD_PHASE_PRINTING;
    strcpy(peer.job, "bracket");
    pd_bp_apply_peer(&st, &peer, false);
    pd_bp_session_start(&st, 1000000);
    uint32_t gen = st.snap.job_gen;
    merged(&st, "delta_temps.json");
    CHECK(!st.snap.error);
    CHECK(!st.snap.warning);
    CHECK_STR(st.snap.job, "bracket");
    CHECK(st.snap.job_gen == gen);
    merged_json(&st, "{\"print\":{\"gcode_file\":\"/data/Metadata/plate_9.gcode\",\"subtask_name\":\"other\"}}");
    CHECK(st.snap.job_gen == gen);
    CHECK_STR(st.snap.job, "other");
}

/** Tray-only reports must not recover a direct cache from before a follow, even for the same active slot. */
static void test_peer_takeover_material(void)
{
    pd_bp_state_t st;
    const char *tray[] = {"{\"print\":{\"ams\":{\"tray_now\":2}}}", "{\"print\":{\"ams\":{\"tray_now\":254}}}"};
    for (unsigned i = 0; i < 2; ++i) {
        pd_bp_reset(&st);
        merged(&st, "ams_full.json");
        merged_json(&st, tray[i]);
        CHECK_STR(st.snap.material, "ABS");
        pd_printer_snapshot_t peer = st.snap;
        strcpy(peer.material, "PLA");
        peer.link = PD_LINK_LIVE;
        pd_bp_apply_peer(&st, &peer, false);
        pd_bp_session_start(&st, 1000000);
        merged_json(&st, tray[i]);
        CHECK(st.snap.material[0] == 0 && st.snap.material_field.state == PD_FIELD_MISSING);
        merged(&st, "ams_full.json");
        merged_json(&st, tray[i]);
        CHECK_STR(st.snap.material, "ABS");
        CHECK(st.snap.material_field.state == PD_FIELD_FRESH);
    }
}

static void test_ha(void)
{
    pd_ha_input_t in;
    size_t n;
    char *b;
    b = slurp("ha_ok.json", &n);
    CHECK(pd_bp_parse_ha_input(b, n, &in));
    CHECK(in.online && in.phase == PD_PHASE_PRINTING && in.progress == 42 && in.remaining_min == 20 && in.stage == 0);
    CHECK(!in.error && !in.warning);
    free(b);
    b = slurp("ha_nulls.json", &n);
    CHECK(pd_bp_parse_ha_input(b, n, &in));
    CHECK(in.phase == PD_PHASE_IDLE && in.progress == -1 && in.remaining_min == -1 && in.stage == -1 && in.warning);
    free(b);
    b = slurp("ha_minimal.json", &n);
    CHECK(pd_bp_parse_ha_input(b, n, &in));
    CHECK(!in.online && in.phase == PD_PHASE_UNKNOWN && in.progress == -1);
    free(b);
    const char *bad[] = {"ha_bad_phase.json", "ha_missing_online.json", "ha_wrong_version.json", "ha_wrong_types.json",
                         "ha_bad_progress.json"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        b = slurp(bad[i], &n);
        CHECK(!pd_bp_parse_ha_input(b, n, &in));
        free(b);
    }
    CHECK(!pd_bp_parse_ha_input("{}", 2, &in));
    CHECK(!pd_bp_parse_ha_input("[]", 2, &in));
    CHECK(!pd_bp_parse_ha_input("", 0, &in));
    CHECK(!pd_bp_parse_ha_input("{\"version\":1,\"online\":true,\"phase\":\"idle\",\"error\":0,\"warning\":false}", 68, &in));
    CHECK(!pd_bp_parse_ha_input("{\"version\":1,\"online\":true,\"phase\":\"idle\",\"error\":false,\"warning\":false,\"stage\":\"x\"}",
                                84, &in));
    /* Missing warning. */
    const char *nw = "{\"version\":1,\"online\":true,\"phase\":\"idle\",\"error\":false}";
    CHECK(!pd_bp_parse_ha_input(nw, strlen(nw), &in));

    /* Apply to a state. */
    pd_bp_state_t st;
    pd_bp_reset(&st);
    b = slurp("ha_ok.json", &n);
    pd_bp_parse_ha_input(b, n, &in);
    free(b);
    CHECK(pd_bp_apply_ha(&st, &in));
    CHECK(st.snap.phase == PD_PHASE_PRINTING && st.snap.progress == 42 && st.snap.remaining_min == 20 && st.snap.stage == 0);
    CHECK(st.snap.layer == -1 && isnan(st.snap.nozzle) && st.snap.job[0] == 0);
    CHECK(!pd_bp_apply_ha(&st, &in));
    in.phase = PD_PHASE_FINISHED; in.error = true;
    CHECK(pd_bp_apply_ha(&st, &in));
    CHECK(st.snap.phase == PD_PHASE_FINISHED && st.snap.error);
    uint32_t g = st.snap.job_gen;
    in.phase = PD_PHASE_PRINTING;
    CHECK(pd_bp_apply_ha(&st, &in));
    CHECK(st.snap.job_gen == g + 1);
}

/* Fills settings with a bound printer of the given source. */
static void link_settings(pd_settings_t *cfg, pd_source_t source)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->printer.source = source;
    snprintf(cfg->printer.pr_ip, sizeof cfg->printer.pr_ip, "192.168.1.42");
    snprintf(cfg->printer.pr_serial, sizeof cfg->printer.pr_serial, "01P00A3B1234567");
    snprintf(cfg->printer.pr_code, sizeof cfg->printer.pr_code, "12345678");
}

/* Puts the link state into a known baseline before a link test: no printer source, no HA client, not direct. A source
 * change resets the snapshot and the epoch, so each case starts from the same state whatever ran before it. */
static void link_reset(void)
{
    pd_settings_t cfg; /* Baseline settings. */

    CHECK(pd_printer_start() == ESP_OK);
    link_settings(&cfg, PD_SRC_DDP);
    test_settings_set(&cfg);
    pd_printer_ha_up(false);
    pd_printer_relay_direct(false);
    pd_printer_apply(PD_CHG_SOURCE | PD_CHG_PRINTER);
    test_printer_ticks(1);
}

/* Contract: pd_printer.h link transitions, the connection epoch, and the source selection. Defect: a report without
 * a phase makes the link live, a reconnect keeps LIVE, an offline or auth failure is ignored, or a stale link becomes
 * waiting again. No stronger test: the settings tests cover only the stored source. The case starts from a reset
 * source, so it does not depend on the order of the other cases. */
static void test_link_transitions(void)
{
    /* Settings, the epoch after the first tick, the snapshot, and a report document. */
    pd_settings_t cfg;

    link_reset();
    link_settings(&cfg, PD_SRC_BAMBU);
    test_settings_set(&cfg);
    CHECK(pd_printer_start() == ESP_OK);
    pd_printer_apply(PD_CHG_SOURCE | PD_CHG_PRINTER);
    test_printer_ticks(1);
    uint32_t epoch = pd_printer_bambu_epoch();
    pd_printer_snapshot_t snap;
    size_t n;
    char *doc;

    /* A new session starts at CONNECTING. */
    pd_printer_bambu_session_start(epoch);
    pd_printer_get(&snap);
    CHECK(snap.source == PD_SRC_BAMBU && snap.link == PD_LINK_CONNECTING);

    /* The report subscription succeeds: the link waits for the first valid report, with no log line. */
    int logs = test_log_count();
    pd_printer_bambu_link(epoch, PD_LINK_WAITING);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_WAITING);
    CHECK(test_log_count() == logs);

    /* A report without a phase keeps the link waiting. */
    doc = slurp("delta_progress.json", &n);
    CHECK(!pd_printer_bambu_feed(epoch, doc, n));
    free(doc);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_WAITING);

    /* The first report with a valid gcode_state makes the link live. */
    doc = slurp("state_running.json", &n);
    CHECK(pd_printer_bambu_feed(epoch, doc, n));
    free(doc);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_LIVE);

    /* A reconnect waits again, and a lost connection goes offline. */
    pd_printer_bambu_session_start(epoch);
    pd_printer_bambu_link(epoch, PD_LINK_WAITING);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_WAITING);
    pd_printer_bambu_link(epoch, PD_LINK_OFFLINE);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_OFFLINE);

    /* A stale link stays stale when the session subscribes or starts again. */
    pd_printer_bambu_link(epoch, PD_LINK_STALE);
    pd_printer_bambu_link(epoch, PD_LINK_WAITING);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_STALE);
    pd_printer_bambu_link(epoch, PD_LINK_CONNECTING);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_STALE);
    /* OFFLINE and AUTH_FAILED still win over a waiting link. */
    pd_printer_bambu_link(epoch, PD_LINK_OFFLINE);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_OFFLINE);
    pd_printer_bambu_session_start(epoch);
    pd_printer_bambu_link(epoch, PD_LINK_WAITING);
    pd_printer_bambu_link(epoch, PD_LINK_AUTH_FAILED);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_AUTH_FAILED);
}

/* Contract: pd_printer.h, a live link becomes stale after 60 s without a report, both when a reader takes the snapshot
 * and when the housekeeping task runs. Defect: a missing or shifted 60 s check on either path, so a dead printer link
 * keeps showing live status. No stronger test: only this suite runs pd_printer.c, and the clock is a stub here. */
static void test_link_goes_stale(void)
{
    pd_settings_t cfg;            /* Bambu settings. */
    pd_printer_snapshot_t snap;   /* Read snapshot. */
    uint32_t epoch;               /* Session epoch. */
    size_t n;                     /* Report length. */
    char *doc;                    /* Report document. */

    link_reset();
    link_settings(&cfg, PD_SRC_BAMBU);
    test_settings_set(&cfg);
    pd_printer_apply(PD_CHG_SOURCE | PD_CHG_PRINTER);
    test_printer_ticks(1);
    epoch = pd_printer_bambu_epoch();
    pd_printer_bambu_session_start(epoch);
    pd_printer_bambu_link(epoch, PD_LINK_WAITING);
    test_clock_set(1000000);
    doc = slurp("state_running.json", &n);
    CHECK(pd_printer_bambu_feed(epoch, doc, n));
    free(doc);

    /* Exactly 60 s after the report the link is still live on both paths. */
    test_clock_set(1000000 + 60000000);
    test_printer_ticks(1);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_LIVE);
    /* 1 us later a reader sees it stale. */
    test_clock_set(1000000 + 60000001);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_STALE);
    /* The task stores the stale state: it stays when the clock returns to the report time. */
    test_printer_ticks(1);
    test_clock_set(1000000);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_STALE);
    test_clock_set(0);
    link_reset();
}

/** Send a direct snapshot through the real codec to the follower, without a socket. */
static pd_printer_snapshot_t follow(const char *serial, const pd_printer_snapshot_t *direct, int64_t now)
{
    uint8_t pkt[PD_RELAY_MAX_PKT];
    pd_relay_rank_t sender = {.rev = 4};
    pd_printer_snapshot_t peer = {0}, snap;
    uint32_t gen;
    test_clock_set(now);
    size_t len = pd_relay_encode(pkt, sizeof(pkt), PD_RELAY_T_SNAPSHOT, serial, &sender, direct, NULL, now);
    CHECK(len > 0);
    CHECK(pd_relay_decode_snapshot(pkt, len, now, &peer, &gen));
    pd_printer_relay_input(serial, &peer, false);
    pd_printer_get(&snap);
    return snap;
}

/** Only a current-session reading confirms the bed, even if a delta precedes the first relay packet. */
static void test_bed_confirmation(void)
{
    pd_settings_t cfg;
    pd_printer_snapshot_t snap, retained, measured, cleared, reconnected;
    const char *hot = "{\"print\":{\"gcode_state\":\"RUNNING\",\"bed_temper\":80}}";
    const char *invalid = "{\"print\":{\"bed_temper\":3000}}";
    const char *delta = "{\"print\":{\"ams\":{\"tray_now\":254},\"vt_tray\":{\"id\":254,\"tray_type\":\"ABS\"}}}";
    const char *clear = "{\"print\":{\"bed_temper\":null}}";

    link_reset();
    link_settings(&cfg, PD_SRC_BAMBU);
    test_settings_set(&cfg);
    pd_printer_relay_direct(true);
    pd_printer_apply(PD_CHG_SOURCE | PD_CHG_PRINTER);
    test_printer_ticks(1);
    uint32_t epoch = pd_printer_bambu_epoch();
    test_clock_set(1000000);
    CHECK(pd_printer_bambu_feed(epoch, hot, strlen(hot)));
    test_clock_set(49000000);
    CHECK(pd_printer_bambu_feed(epoch, invalid, strlen(invalid)));
    test_clock_set(50500000);
    CHECK(pd_printer_bambu_feed(epoch, delta, strlen(delta)));
    pd_printer_get(&retained);
    CHECK(retained.bed == 80 && retained.bed_field.state == PD_FIELD_MISSING);
    CHECK(retained.last_report_us == 50500000 && retained.bed_received_us == 1000000 && retained.bed_lag_s == 0);
    test_clock_set(62000000);
    CHECK(pd_printer_bambu_feed(epoch, hot, strlen(hot)));
    pd_printer_get(&measured);
    CHECK(measured.bed_received_us == 62000000 && measured.bed_lag_s == 0);
    CHECK(pd_printer_bambu_feed(epoch, clear, strlen(clear)));
    pd_printer_get(&cleared);
    CHECK(isnan(cleared.bed) && cleared.bed_received_us == 0);
    CHECK(pd_printer_bambu_feed(epoch, hot, strlen(hot)));
    pd_printer_bambu_session_start(epoch);
    CHECK(pd_printer_bambu_feed(epoch, delta, strlen(delta)));
    pd_printer_get(&reconnected);
    CHECK(reconnected.bed == 80 && reconnected.bed_received_us == 0);

    pd_printer_relay_direct(false);
    test_printer_ticks(1);
    const char *serial = cfg.printer.pr_serial;
    /* Half seconds on each side of the last report must not lose one second at expiry. */
    snap = follow(serial, &retained, 60000000);
    CHECK(snap.bed == 80 && snap.bed_field.state == PD_FIELD_MISSING && snap.bed_field.age_s == 0);
    CHECK(snap.bed_received_us == 60000000 && snap.bed_lag_s == 59);
    snap = follow(serial, &retained, 61000000);
    CHECK(snap.bed_received_us == 61000000 && snap.bed_lag_s == 60);
    snap = follow(serial, &measured, 63000000);
    CHECK(snap.bed_received_us == 63000000 && snap.bed_lag_s == 1);
    snap = follow(serial, &cleared, 64000000);
    CHECK(isnan(snap.bed) && snap.bed_received_us == 0 && snap.bed_lag_s == 0);
    snap = follow(serial, &measured, 65000000);
    CHECK(snap.bed == 80 && snap.bed_lag_s == 3);
    snap = follow(serial, &reconnected, 66000000);
    CHECK(snap.link == PD_LINK_LIVE && snap.material_field.state == PD_FIELD_FRESH);
    CHECK_STR(snap.material, "ABS");
    CHECK(snap.bed == 80 && snap.bed_field.state == PD_FIELD_MISSING);
    CHECK(snap.bed_received_us == 0 && snap.bed_lag_s == 0);
    test_clock_set(0);
    link_reset();
}

/* Contract: pd_printer.h HA source and pd_printer_ha_up(). Defect: the HA client flag moves the link while another
 * source is selected, a source change to HA does not wait for a snapshot, or a disconnect while waiting does not
 * return to connecting. No stronger test: the HA parser case stops at the snapshot. The case sets its own Bambu
 * source first, so it does not depend on the order of the other cases. */
static void test_ha_link(void)
{
    /* Settings with the HA source, the snapshot, and a snapshot document. */
    pd_settings_t cfg;
    pd_printer_snapshot_t snap;
    size_t n;

    /* Start from a bound Bambu source, whatever the previous case left. */
    link_reset();
    link_settings(&cfg, PD_SRC_BAMBU);
    test_settings_set(&cfg);
    pd_printer_apply(PD_CHG_SOURCE | PD_CHG_PRINTER);
    test_printer_ticks(1);

    /* The HA client comes up while the source is still Bambu: the flag is set, the link is not. */
    pd_printer_ha_up(true);
    pd_printer_get(&snap);
    CHECK(snap.source == PD_SRC_BAMBU && snap.link != PD_LINK_WAITING);

    /* A source change to HA with the client up starts the link at WAITING. */
    link_settings(&cfg, PD_SRC_HA);
    test_settings_set(&cfg);
    pd_printer_apply(PD_CHG_SOURCE);
    test_printer_ticks(1);
    pd_printer_get(&snap);
    CHECK(snap.source == PD_SRC_HA && snap.link == PD_LINK_WAITING);

    /* A disconnect while waiting returns to CONNECTING, and a reconnect waits again. */
    pd_printer_ha_up(false);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_CONNECTING);
    pd_printer_ha_up(true);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_WAITING);

    /* The first snapshot makes the link live, and a later disconnect keeps it live. */
    char *doc = slurp("ha_ok.json", &n);
    CHECK(pd_printer_ha_input(doc, n) == ESP_OK);
    free(doc);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_LIVE);
    pd_printer_ha_up(false);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_LIVE);
}

/* Test justification. Contract: the printer link rule for ddp: ddp is not a printer source, its link is off,
 * and the adapters and HA input do not run (the light suite covers the receiver switch). Defect that fails the
 * test: the source change leaves a connecting or waiting link, an HA snapshot or an HA client flag moves the
 * link, a full report request goes to a printer, or the Bambu adapter stays on.
 * No stronger test: the settings tests cover only the stored source, and the other link tests in this file set
 * only bambu and ha. */
static void test_ddp_source(void)
{
    /* Settings with the ddp source, the snapshot, and a snapshot document. */
    pd_settings_t cfg;
    pd_printer_snapshot_t snap;
    size_t n;

    /* Start from a live HA link, whatever the previous case left. */
    link_reset();
    link_settings(&cfg, PD_SRC_HA);
    test_settings_set(&cfg);
    pd_printer_ha_up(true);
    pd_printer_apply(PD_CHG_SOURCE);
    test_printer_ticks(1);
    char *doc = slurp("ha_ok.json", &n);
    CHECK(pd_printer_ha_input(doc, n) == ESP_OK);
    free(doc);
    pd_printer_get(&snap);
    CHECK(snap.source == PD_SRC_HA && snap.link == PD_LINK_LIVE);

    /* A source change to ddp ends the printer link and stops the adapters. */
    link_settings(&cfg, PD_SRC_DDP);
    test_settings_set(&cfg);
    pd_printer_apply(PD_CHG_SOURCE);
    test_printer_ticks(1);
    pd_printer_get(&snap);
    CHECK(snap.source == PD_SRC_DDP && snap.link == PD_LINK_OFF);
    CHECK(!test_bambu_enabled());

    /* An HA client coming up does not move the link, and an HA snapshot changes nothing. */
    pd_printer_ha_up(true);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_OFF);
    doc = slurp("ha_ok.json", &n);
    CHECK(pd_printer_ha_input(doc, n) == ESP_OK);
    free(doc);
    pd_printer_get(&snap);
    CHECK(snap.source == PD_SRC_DDP && snap.link == PD_LINK_OFF);

    /* A full report request is refused, as with none. */
    CHECK(pd_printer_request_full() == ESP_ERR_INVALID_STATE);

    /* A source change back to a printer source waits for HA input again. */
    link_settings(&cfg, PD_SRC_HA);
    test_settings_set(&cfg);
    pd_printer_apply(PD_CHG_SOURCE);
    test_printer_ticks(1);
    pd_printer_get(&snap);
    CHECK(snap.source == PD_SRC_HA && snap.link == PD_LINK_WAITING);
}

/* Contract: pd_printer.h pd_printer_relay_input(): only a follower snapshot for the bound serial applies, and never
 * while this device is direct. Defect: a direct device applies a follower snapshot, an unbound serial changes the
 * snapshot, or the new_job flag is lost. No stronger test: no other case sends relay input. The case starts not
 * direct and from another source, so it does not depend on the order of the other cases. */
static void test_relay_gate(void)
{
    /* Settings with a new Bambu binding, the snapshot, and a follower snapshot. */
    pd_settings_t cfg;
    pd_printer_snapshot_t snap, before, in;
    size_t n;

    /* Start not direct and from another source, so the new binding is a fresh connection. */
    link_reset();
    /* The relay has not allowed the connection yet, so the client stays off. */
    link_settings(&cfg, PD_SRC_BAMBU);
    snprintf(cfg.printer.pr_serial, sizeof cfg.printer.pr_serial, "01P00A3B7654321");
    test_settings_set(&cfg);
    pd_printer_apply(PD_CHG_SOURCE | PD_CHG_PRINTER);
    test_printer_ticks(1);
    CHECK(!test_bambu_enabled());
    uint32_t epoch = pd_printer_bambu_epoch();

    /* DIRECT allows the connection and starts a new epoch. */
    pd_printer_relay_direct(true);
    test_printer_ticks(1);
    CHECK(test_bambu_enabled());
    CHECK(pd_printer_bambu_epoch() != epoch);
    epoch = pd_printer_bambu_epoch();
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_CONNECTING);

    /* While direct, a follower snapshot is ignored. */
    memset(&in, 0, sizeof in);
    in.source = PD_SRC_BAMBU;
    in.link = PD_LINK_LIVE;
    in.phase = PD_PHASE_PRINTING;
    in.progress = 40;
    snprintf(in.job, sizeof in.job, "a.3mf");
    in.last_report_us = 1;
    pd_printer_relay_input("01P00A3B7654321", &in, true);
    pd_printer_get(&snap);
    CHECK(snap.phase == PD_PHASE_UNKNOWN && snap.link == PD_LINK_CONNECTING);

    /* Leaving DIRECT disables the client, starts a new epoch, and keeps the last data. */
    pd_printer_relay_direct(false);
    test_printer_ticks(1);
    CHECK(!test_bambu_enabled());
    CHECK(pd_printer_bambu_epoch() != epoch);
    epoch = pd_printer_bambu_epoch();
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_CONNECTING);

    /* A follower snapshot now applies, and the job counter follows the new_job flag. */
    pd_printer_relay_input("01P00A3B7654321", &in, false);
    pd_printer_get(&snap);
    CHECK(snap.link == PD_LINK_LIVE && snap.phase == PD_PHASE_PRINTING && snap.progress == 40);
    CHECK_STR(snap.job, "a.3mf");
    CHECK(snap.last_report_us == 1);
    uint32_t gen = snap.job_gen;
    in.job_gen = 9;
    pd_printer_relay_input("01P00A3B7654321", &in, false);
    pd_printer_get(&snap);
    CHECK(snap.job_gen == gen);
    pd_printer_relay_input("01P00A3B7654321", &in, true);
    pd_printer_get(&snap);
    CHECK(snap.job_gen == gen + 1);

    /* A snapshot for a serial that is no longer bound is ignored. */
    in.progress = 90;
    pd_printer_get(&before);
    pd_printer_relay_input("01P00A3B0000000", &in, true);
    pd_printer_get(&snap);
    CHECK(snap.progress == before.progress && snap.job_gen == before.job_gen);

    /* A report for the old epoch is dropped. */
    char *doc = slurp("state_running.json", &n);
    CHECK(!pd_printer_bambu_feed(epoch - 1, doc, n));
    free(doc);

    /* With the HA source, a follower snapshot changes nothing. */
    link_settings(&cfg, PD_SRC_HA);
    test_settings_set(&cfg);
    pd_printer_apply(PD_CHG_SOURCE);
    test_printer_ticks(1);
    pd_printer_get(&before);
    pd_printer_relay_input("01P00A3B7654321", &in, true);
    pd_printer_get(&snap);
    CHECK(snap.source == PD_SRC_HA && snap.phase == before.phase && snap.link == before.link);
    CHECK(snap.last_report_us == before.last_report_us && snap.job_gen == before.job_gen);
}

static pd_found_printer_t found;

static bool fan_merge(pd_bp_state_t *st, const char *member)
{
    char j[128];
    snprintf(j, sizeof j, "{\"print\":{\"command\":\"push_status\",%s}}", member);
    return pd_bp_merge(st, j, strlen(j), NULL) == PD_BP_MERGED;
}

static void test_fan(void)
{
    pd_bp_state_t st;
    bool chg;
    pd_bp_reset(&st);
    CHECK(st.snap.fan == -1);
    /* The full P1S report carries "15", the top of the scale. */
    CHECK(merge(&st, "full_p1s.json", &chg) == PD_BP_MERGED && chg);
    CHECK(st.snap.fan == 100);
    /* String values on the 0..15 scale. */
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":\"0\"") && st.snap.fan == 0);
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":\"7\"") && st.snap.fan == 47);
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":\"15\"") && st.snap.fan == 100);
    /* Number values work too. */
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":8") && st.snap.fan == 53);
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":0") && st.snap.fan == 0);
    /* A change is reported, the same value is not. */
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":\"7\""));
    {
        const char *j = "{\"print\":{\"cooling_fan_speed\":\"7\"}}";
        chg = true;
        CHECK(pd_bp_merge(&st, j, strlen(j), &chg) == PD_BP_MERGED && !chg && st.snap.fan == 47);
        j = "{\"print\":{\"cooling_fan_speed\":\"8\"}}";
        CHECK(pd_bp_merge(&st, j, strlen(j), &chg) == PD_BP_MERGED && chg && st.snap.fan == 53);
    }
    /* A delta without the field keeps the last value. */
    CHECK(merge(&st, "delta_progress.json", &chg) == PD_BP_MERGED && st.snap.fan == 53);
    CHECK(merge(&st, "delta_temps.json", &chg) == PD_BP_MERGED && st.snap.fan == 53);
    /* Non-numeric and wrong-type values are ignored. */
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":\"abc\"") && st.snap.fan == 53);
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":\"\"") && st.snap.fan == 53);
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":null") && st.snap.fan == 53);
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":true") && st.snap.fan == 53);
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":[1]") && st.snap.fan == 53);
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":{\"a\":1}") && st.snap.fan == 53);
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":\"nan\"") && st.snap.fan == 53);
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":\"1234567890123456789\"") && st.snap.fan == 53);
    /* Out-of-scale values clamp to 0..100. */
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":\"99\"") && st.snap.fan == 100);
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":\"-3\"") && st.snap.fan == 0);
    /* A new job keeps the fan; it is not a per-job value. */
    CHECK(fan_merge(&st, "\"cooling_fan_speed\":\"15\"") && st.snap.fan == 100);
    merged(&st, "state_idle.json");
    merged(&st, "state_running.json");
    CHECK(st.snap.fan == 100);
    /* A reset makes the fan unknown again. */
    pd_bp_reset(&st);
    CHECK(st.snap.fan == -1);
    /* HA input never carries a fan: the fan becomes unknown. */
    {
        pd_ha_input_t in;
        size_t n;
        char *b;
        merged(&st, "full_p1s.json");
        CHECK(st.snap.fan == 100);
        b = slurp("ha_ok.json", &n);
        CHECK(pd_bp_parse_ha_input(b, n, &in));
        free(b);
        CHECK(pd_bp_apply_ha(&st, &in));
        CHECK(st.snap.fan == -1);
        /* The same input again changes nothing. */
        CHECK(!pd_bp_apply_ha(&st, &in) && st.snap.fan == -1);
    }
}

static bool ssdp(const char *name)
{
    size_t n;
    char *b = slurp(name, &n);
    bool ok = pd_bp_ssdp_parse(b, n, &found);
    free(b);
    return ok;
}

static void test_ssdp(void)
{
    CHECK(ssdp("ssdp_notify.txt"));
    CHECK_STR(found.serial, "01P00A3B1234567");
    CHECK_STR(found.ip, "192.168.1.42");
    CHECK_STR(found.model, "C12");
    CHECK_STR(found.name, "Workshop P1S");
    /* Lower-case and mixed-case headers, URL location, uuid prefix, spaces trimmed. */
    CHECK(ssdp("ssdp_response.txt"));
    CHECK_STR(found.serial, "03W00X1234567");
    CHECK_STR(found.ip, "192.168.1.63");
    CHECK_STR(found.model, "BL-P001");
    CHECK_STR(found.name, "X1C Lab");
    CHECK(!ssdp("ssdp_byebye.txt"));
    CHECK(!ssdp("ssdp_msearch.txt"));
    CHECK(!ssdp("ssdp_bad_ip.txt"));
    CHECK(!ssdp("ssdp_no_usn.txt"));
    CHECK(!pd_bp_ssdp_parse("", 0, &found));
    CHECK(!pd_bp_ssdp_parse("garbage", 7, &found));
    /* Missing model and name are allowed. */
    const char *m = "NOTIFY * HTTP/1.1\r\nLocation: 10.1.2.3\r\nUSN: ABC123\r\n\r\n";
    CHECK(pd_bp_ssdp_parse(m, strlen(m), &found));
    CHECK_STR(found.ip, "10.1.2.3");
    CHECK(found.model[0] == 0 && found.name[0] == 0);
}

/* Contract: system contract 5.2 parser rules. AMS tray_now resolves to a 24-byte material string through a
 * 16 x 4 cache; 254 is the external spool and 255 unloaded; deltas keep prior metadata; null and empty clear;
 * malformed or unsupported ids are unknown at once; reconnect marks tray and material unconfirmed; a binding
 * change clears the cache; print.chamber_temper is optional. pd_bp_apply_peer copies relay metadata.
 * Defect caught: resolving a missing slot to the prior material or to a default, keeping a stale tray after a
 * change, accepting 254/255 as AMS slots, or losing metadata through the relay. No stronger test exists: the
 * merge is the only consumer of these report shapes, so exact fixtures exercise the whole path without hardware. */
static void test_ams_metadata(void)
{
    pd_bp_state_t st;
    bool chg;
    pd_bp_reset(&st);
    CHECK(st.snap.tray_kind == PD_TRAY_NONE && st.snap.tray_ams == -1 && st.snap.tray_slot == -1);
    CHECK(st.snap.material[0] == 0 && st.snap.tray_field.state == PD_FIELD_MISSING);
    merged(&st, "ams_full.json");
    CHECK(st.snap.tray_kind == PD_TRAY_AMS && st.snap.tray_ams == 0 && st.snap.tray_slot == 1);
    CHECK_STR(st.snap.material, "PETG");
    CHECK(st.snap.tray_field.state == PD_FIELD_FRESH && st.snap.material_field.state == PD_FIELD_FRESH);
    CHECK(st.snap.chamber_valid && st.snap.chamber_c > 38.3f && st.snap.chamber_c < 38.5f);
    CHECK(st.snap.bed_field.state == PD_FIELD_FRESH);
    /* A delta without AMS keeps the material and tray; the bed keeps its value but not its freshness. */
    CHECK(merge(&st, "ams_delta.json", &chg) == PD_BP_MERGED && chg);
    CHECK_STR(st.snap.material, "PETG");
    CHECK(st.snap.tray_kind == PD_TRAY_AMS && st.snap.tray_slot == 1);
    CHECK(st.snap.bed == 60.5f && st.snap.bed_field.state == PD_FIELD_MISSING);
    CHECK(st.snap.chamber_valid && st.snap.chamber_c > 38.3f);
    /* A tray change resolves from the cache; a slot with no cached entry is unknown at once. */
    merged(&st, "ams_tray_change.json");
    CHECK(st.snap.tray_ams == 1 && st.snap.tray_slot == 1);
    CHECK_STR(st.snap.material, "PLA-CF");
    {
        const char *j = "{\"print\":{\"ams\":{\"tray_now\":\"9\"}}}";
        bool c2;
        CHECK(pd_bp_merge(&st, j, strlen(j), &c2) == PD_BP_MERGED && c2);
        CHECK(st.snap.tray_kind == PD_TRAY_AMS && st.snap.tray_ams == 2 && st.snap.tray_slot == 1);
        CHECK(st.snap.material[0] == 0 && st.snap.material_field.state == PD_FIELD_MISSING);
    }
    /* Documented 254 is the external spool. */
    merged(&st, "ams_external.json");
    CHECK(st.snap.tray_kind == PD_TRAY_EXT && st.snap.external_spool && st.snap.tray_ams == -1);
    CHECK_STR(st.snap.material, "ABS");
    /* An explicit empty tray_type clears the cached entry and the active material. */
    merged(&st, "ams_full.json");
    CHECK_STR(st.snap.material, "PETG");
    merged(&st, "ams_unknown_material.json");
    CHECK(st.snap.tray_kind == PD_TRAY_AMS && st.snap.tray_slot == 2);
    CHECK(st.snap.material[0] == 0 && st.snap.material_field.state == PD_FIELD_MISSING);
    /* A malformed unit id, an unsupported tray_now, and an ambiguous vt_tray are unknown, never the prior tray. */
    merged(&st, "ams_malformed.json");
    CHECK(st.snap.tray_kind == PD_TRAY_NONE && st.snap.material[0] == 0 && !st.snap.external_spool);
    /* Null tray_now and null vt_tray clear the active spool and the external record. */
    merged(&st, "ams_external.json");
    merged(&st, "ams_null.json");
    CHECK(st.snap.tray_kind == PD_TRAY_NONE && !st.snap.external_spool && st.snap.material[0] == 0);
    /* Reconnect marks tray and material unconfirmed until a report names the tray again. */
    merged(&st, "ams_full.json");
    {
        int64_t t = st.snap.last_report_us + 1000000;
        pd_bp_session_start(&st, t < 2 ? 2 : t);
    }
    CHECK(st.snap.tray_field.state == PD_FIELD_UNCONFIRMED);
    CHECK(st.snap.material_field.state == PD_FIELD_UNCONFIRMED);
    merged(&st, "ams_delta.json");
    CHECK(st.snap.tray_field.state == PD_FIELD_UNCONFIRMED);
    CHECK(st.snap.material_field.state == PD_FIELD_UNCONFIRMED);
    merged(&st, "ams_tray_change.json");
    CHECK(st.snap.tray_field.state == PD_FIELD_FRESH);
    CHECK(st.snap.material_field.state == PD_FIELD_FRESH);
    /* A binding change clears the cache: a later delta cannot resolve the old material. */
    pd_bp_reset(&st);
    merged(&st, "ams_delta.json");
    CHECK(st.snap.tray_kind == PD_TRAY_NONE && st.snap.material[0] == 0);
    {
        const char *j = "{\"print\":{\"ams\":{\"tray_now\":\"1\"}}}";
        CHECK(pd_bp_merge(&st, j, strlen(j), NULL) == PD_BP_MERGED);
        CHECK(st.snap.tray_kind == PD_TRAY_AMS && st.snap.tray_slot == 1 && st.snap.material[0] == 0);
    }
    /* Relay metadata copies through pd_bp_apply_peer; absent metadata is unknown. */
    {
        pd_printer_snapshot_t in;
        pd_printer_snapshot_t none;
        pd_bp_reset(&st);
        memset(&in, 0, sizeof in);
        in.link = PD_LINK_LIVE;
        in.phase = PD_PHASE_PRINTING;
        in.tray_kind = PD_TRAY_AMS;
        in.tray_ams = 1;
        in.tray_slot = 2;
        snprintf(in.material, sizeof in.material, "PETG");
        in.chamber_valid = true;
        in.chamber_c = 41.0f;
        in.phase_field.state = PD_FIELD_FRESH;
        in.bed_field.state = PD_FIELD_FRESH;
        in.tray_field.state = PD_FIELD_FRESH;
        in.material_field.state = PD_FIELD_FRESH;
        CHECK(pd_bp_apply_peer(&st, &in, false));
        CHECK(st.snap.tray_kind == PD_TRAY_AMS && st.snap.tray_ams == 1 && st.snap.tray_slot == 2);
        CHECK_STR(st.snap.material, "PETG");
        CHECK(st.snap.chamber_valid && st.snap.chamber_c == 41.0f);
        CHECK(st.snap.material_field.state == PD_FIELD_FRESH);
        memset(&none, 0, sizeof none);
        none.link = PD_LINK_LIVE;
        none.phase = PD_PHASE_PRINTING;
        none.tray_ams = -1;
        none.tray_slot = -1;
        none.chamber_c = NAN;
        none.phase_field.state = PD_FIELD_MISSING;
        none.bed_field.state = PD_FIELD_MISSING;
        none.tray_field.state = PD_FIELD_MISSING;
        none.material_field.state = PD_FIELD_MISSING;
        CHECK(pd_bp_apply_peer(&st, &none, false));
        CHECK(st.snap.tray_kind == PD_TRAY_NONE && st.snap.material[0] == 0 && !st.snap.chamber_valid);
    }
}

/* Contract: a delta without tray_now that blanks tray_type of the active AMS tray or of the active external spool
 * clears the resolved material and marks it MISSING. Defect caught: the cache entry clears but the snapshot keeps
 * the old material as if it were still loaded. No stronger test exists: test_ams_metadata blanks a tray only in a
 * document that also names tray_now, which resolves the material again and hides the stale snapshot. */
static void test_active_tray_blank(void)
{
    pd_bp_state_t st;
    bool chg = false;
    const char *ams = "{\"print\":{\"ams\":{\"ams\":[{\"id\":0,\"tray\":[{\"id\":1,\"tray_type\":\"\"}]}]}}}";
    const char *ext = "{\"print\":{\"vt_tray\":{\"id\":254,\"tray_type\":\"\"}}}";

    pd_bp_reset(&st);
    merged(&st, "ams_full.json");
    CHECK(st.snap.tray_kind == PD_TRAY_AMS && st.snap.tray_ams == 0 && st.snap.tray_slot == 1);
    CHECK_STR(st.snap.material, "PETG");
    CHECK(pd_bp_merge(&st, ams, strlen(ams), &chg) == PD_BP_MERGED && chg);
    CHECK(st.snap.tray_kind == PD_TRAY_AMS && st.snap.tray_slot == 1);
    CHECK_STR(st.snap.material, "");
    CHECK(st.snap.material_field.state == PD_FIELD_MISSING);

    merged(&st, "ams_external.json");
    CHECK_STR(st.snap.material, "ABS");
    chg = false;
    CHECK(pd_bp_merge(&st, ext, strlen(ext), &chg) == PD_BP_MERGED && chg);
    CHECK(st.snap.tray_kind == PD_TRAY_EXT);
    CHECK_STR(st.snap.material, "");
    CHECK(st.snap.material_field.state == PD_FIELD_MISSING);
}

/* Contract: pd_printer_get() before pd_printer_start() reports "nothing known": the source is none, the link
 * is off, and numeric fields are -1 or NaN, the same unknown sentinel the merge uses. Defect: a zeroed
 * snapshot reports 0 deg C temperatures and a 0 progress, which a UI would show as real readings. This case runs
 * first, before any case starts the printer owner. */
static void test_snapshot_before_init(void)
{
    pd_printer_snapshot_t snap;

    memset(&snap, 0xA5, sizeof(snap));
    pd_printer_get(&snap);
    CHECK(snap.source == PD_SRC_NONE);
    CHECK(snap.link == PD_LINK_OFF);
    CHECK(snap.phase == PD_PHASE_UNKNOWN);
    CHECK(snap.progress == -1 && snap.fan == -1);
    CHECK(snap.remaining_min == -1 && snap.layer == -1 && snap.total_layers == -1);
    CHECK(isnan(snap.nozzle) && isnan(snap.nozzle_target) && isnan(snap.bed) && isnan(snap.bed_target));
    CHECK(snap.stage == -1);
}

int main(void)
{
    test_snapshot_before_init();
    test_full_and_delta();
    test_ams_metadata();
    test_active_tray_blank();
    test_phase_map();
    test_start_sequence();
    test_print_error();
    test_hms();
    test_warning_code();
    test_finish_and_jobs();
    test_nulls_and_types();
    test_reject_ignore();
    test_session_phase();
    test_peer_takeover_state();
    test_peer_takeover_material();
    test_ha();
    test_link_transitions();
    test_link_goes_stale();
    test_bed_confirmation();
    test_ha_link();
    test_ddp_source();
    test_relay_gate();
    test_fan();
    test_ssdp();
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
