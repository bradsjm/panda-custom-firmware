/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure light policy: frame decisions without any hardware access.
 *
 * Implements pd_light_logic.h. The logic moved here unchanged from pd_light.c, except that the
 * policy statics live in pd_light_model_t, the settings, snapshot, and command arrive per step,
 * and the four listed behavior fixes apply: only a plan, profile, music, brightness, or reverse
 * change starts or cuts a crossfade; progress is gated on a live link; audio demand follows the
 * music plan; the status follows the same command snapshot as the plan. It logs nothing: the
 * shell logs the finished-hold start from out.status.finish_hold.
 * Owner: light.
 */
#include <math.h>
#include <string.h>

#include "pd_light_logic.h"

#include "pd_fx.h"

/** Duration in microseconds of the progress ease. */
#define PD_LOGIC_PROGRESS_EASE_US 300000
/** Largest progress jump that eases instead of snapping, in percent. */
#define PD_LOGIC_PROGRESS_JUMP 25
/** Duration in microseconds of one boot-check wipe, 500 ms. */
#define PD_LOGIC_BOOT_WIPE_US 500000
/** Duration in microseconds of the whole boot check: three wipes, 1.5 s. */
#define PD_LOGIC_BOOT_US (3 * PD_LOGIC_BOOT_WIPE_US)
/** Duration in microseconds in which one boot-check wipe fills the bar, 80 percent of the wipe. */
#define PD_LOGIC_BOOT_FILL_US (PD_LOGIC_BOOT_WIPE_US * 4 / 5)
/** Intensity of the diagnostic patterns, 20 percent of full scale. */
#define PD_LOGIC_DIAG_GAIN 51

/**
 * Margin in deg C by which a heater must be below its target to count as heating. A smaller gap is
 * normal control ripple around a reached target.
 */
static const float k_heating_margin_c = 5.0f;

/** Dim blue breathing shown in printer mode while the link or the phase is unknown. */
static const pd_profile_t k_unknown_profile = {
    .fx = PD_FX_BREATHING,
    .color = {.r = 0x28, .g = 0x70, .b = 0xff},
    .brightness = 20,
    .speed = 25,
    .speed_fan = false,
    .fill = false,
    .rest = {.r = 0, .g = 0, .b = 0},
};

/** Dim magenta breathing shown in printer mode while the printer link is lost. */
static const pd_profile_t k_problem_profile = {
    .fx = PD_FX_BREATHING,
    .color = {.r = 0xff, .g = 0x00, .b = 0xc0},
    .brightness = 35,
    .speed = 25,
    .speed_fan = false,
    .fill = false,
    .rest = {.r = 0, .g = 0, .b = 0},
};

void pd_light_model_init(pd_light_model_t *m)
{
    if (m == NULL) {
        return;
    }
    memset(m, 0, sizeof(*m));
    m->prog_shown = -1.0f;
    m->prog_target = -1.0f;
}

void pd_light_sanitize(pd_settings_t *cfg, bool has_audio)
{
    if (cfg == NULL) {
        return;
    }
    /* The strip driver holds PD_LED_MAX pixels. */
    if (cfg->light.led_count < 1) {
        cfg->light.led_count = 1;
    }
    if (cfg->light.led_count > PD_LED_MAX) {
        cfg->light.led_count = PD_LED_MAX;
    }
    /* The percentage fields are 0..100. */
    if (cfg->light.brightness > 100) {
        cfg->light.brightness = 100;
    }
    /* The current budget range from the wire contract. */
    if (cfg->light.current_ma < PD_CURRENT_MIN_MA) {
        cfg->light.current_ma = PD_CURRENT_MIN_MA;
    }
    if (cfg->light.current_ma > PD_CURRENT_MAX_MA) {
        cfg->light.current_ma = PD_CURRENT_MAX_MA;
    }
    /* An unknown channel order falls back to the stock order. */
    if (cfg->light.color_order > PD_ORDER_BGR) {
        cfg->light.color_order = PD_ORDER_GRB;
    }
    /* Without a microphone, music mode and idle music never render. Manual mode takes over. */
    if (!has_audio) {
        cfg->light.idle_music = false;
        if (cfg->light.mode == PD_MODE_MUSIC) {
            cfg->light.mode = PD_MODE_MANUAL;
        }
    }
    /* The logo percentage is 0..100 and its speed is 1..100. */
    if (cfg->light.logo.brightness > 100) {
        cfg->light.logo.brightness = 100;
    }
    if (cfg->light.logo.speed < 1) {
        cfg->light.logo.speed = 1;
    }
    if (cfg->light.logo.speed > 100) {
        cfg->light.logo.speed = 100;
    }
}

/** Returns the whole seconds left until a deadline. */
static uint16_t seconds_left(int64_t until_us, int64_t now_us)
{
    /* Time left in microseconds, or 0 when the deadline passed. */
    int64_t left_us = until_us - now_us;
    /* The result rounded up to whole seconds. */
    uint16_t left;

    if (left_us <= 0) {
        return 0;
    }
    left = (uint16_t)((left_us + 999999) / 1000000);
    if (left > PD_PREVIEW_MAX_S) {
        left = PD_PREVIEW_MAX_S;
    }
    return left;
}

/** Returns true when the printer reports an error over a live link. A retained error of a dead link does not count. */
static bool live_error(const pd_printer_snapshot_t *snap)
{
    return snap->link == PD_LINK_LIVE && snap->error;
}

/**
 * Returns true when one heater is heating: its actual temperature and target are known, the target
 * is above the cold point, and the heater is more than the margin below the target.
 */
static bool heater_heating(float actual, float target, float cold)
{
    return !isnan(actual) && !isnan(target) && target > cold && target - actual > k_heating_margin_c;
}

/** Returns true when the nozzle or the bed of the snapshot is heating. */
static bool printer_heating(const pd_printer_snapshot_t *snap)
{
    return heater_heating(snap->nozzle, snap->nozzle_target, PD_FX_NOZZLE_COLD_C) ||
           heater_heating(snap->bed, snap->bed_target, PD_FX_BED_COLD_C);
}

/**
 * Resolves the state that the printer mode shows this frame. Only a live link shows an error, the
 * finished hold, or a phase. The preparing phase shows heating while a heater is heating up. Without a
 * live link the unknown indication shows, which reports idle.
 */
static pd_state_id_t resolve_state(const pd_settings_t *cfg, const pd_printer_snapshot_t *snap, bool hold)
{
    if (cfg->light.mode != PD_MODE_PRINTER || snap->link != PD_LINK_LIVE) {
        return PD_ST_IDLE;
    }
    if (snap->error) {
        return PD_ST_ERROR;
    }
    if (hold) {
        return PD_ST_FINISHED;
    }
    if (snap->phase == PD_PHASE_PREPARING) {
        return printer_heating(snap) ? PD_ST_HEATING : PD_ST_PREPARING;
    }
    if (snap->phase == PD_PHASE_PRINTING) {
        return PD_ST_PRINTING;
    }
    if (snap->phase == PD_PHASE_PAUSED) {
        return PD_ST_PAUSED;
    }
    return PD_ST_IDLE;
}

/** Tracks the observed active job and the finished hold. */
static void update_hold(pd_light_model_t *m, const pd_settings_t *cfg, const pd_printer_snapshot_t *snap,
                        int64_t now_us)
{
    /* True while the printer reports an active job. */
    bool active = snap->phase == PD_PHASE_PREPARING || snap->phase == PD_PHASE_PRINTING ||
                  snap->phase == PD_PHASE_PAUSED;

    /* Music and manual modes have no finished hold. */
    if (cfg->light.mode != PD_MODE_PRINTER) {
        m->hold = false;
    }

    if (active) {
        m->active_seen = true;
        m->active_gen = snap->job_gen;
        /* A running job always ends a hold that belongs to an older job. */
        m->hold = false;
    }

    /* An error, a new job, or the deadline ends the hold. */
    if (m->hold && (live_error(snap) || snap->job_gen != m->hold_gen || now_us >= m->hold_end_us)) {
        m->hold = false;
    }

    /* A hold starts only on the change to finished after the same job was seen active. */
    if (cfg->light.mode == PD_MODE_PRINTER && !m->hold && cfg->light.finish_hold_min > 0 &&
        m->prev_phase != PD_PHASE_FINISHED &&
        snap->phase == PD_PHASE_FINISHED && m->active_seen && snap->job_gen == m->active_gen &&
        !live_error(snap)) {
        m->hold = true;
        m->hold_gen = snap->job_gen;
        m->hold_end_us = now_us + (int64_t)cfg->light.finish_hold_min * 60 * 1000000;
    }
    m->prev_phase = snap->phase;
}

/**
 * Updates the wake time and returns true when standby is active. Standby needs the resolved light
 * state to be idle: no running job, no hold, no live error, and no preview.
 */
static bool update_standby(pd_light_model_t *m, const pd_settings_t *cfg, const pd_printer_snapshot_t *snap,
                           const pd_light_cmd_t *cmd, int64_t activity_us, int64_t now_us)
{
    if (activity_us > m->awake_us) {
        m->awake_us = activity_us;
    }
    /* A new job wakes the light. */
    if (snap->job_gen != m->job_gen_seen) {
        m->job_gen_seen = snap->job_gen;
        m->awake_us = now_us;
    }
    /* A power change wakes the light. */
    if (cfg->light.power != m->prev_power) {
        m->prev_power = cfg->light.power;
        m->awake_us = now_us;
    }
    /* A running job, a running hold, or a live error keeps the light awake. */
    if (resolve_state(cfg, snap, m->hold) != PD_ST_IDLE) {
        m->awake_us = now_us;
    }

    /* Standby is a printer-mode behavior with a bound printer. */
    if (cfg->light.mode != PD_MODE_PRINTER || cfg->light.standby_min == 0) {
        return false;
    }
    /* Printer mode with a live link: shows the music profile in place of the idle light. The no-data lights keep precedence. */
    if (cfg->light.idle_music) {
        return false;
    }
    /* Only an idle light without a preview sleeps. This includes a finished or failed printer after the hold. */
    if (resolve_state(cfg, snap, m->hold) != PD_ST_IDLE || cmd->preview) {
        return false;
    }
    return now_us - m->awake_us >= (int64_t)cfg->light.standby_min * 60 * 1000000;
}

/** Returns the eased progress of this frame, or -1 when the printer reports no progress. */
static int update_progress(pd_light_model_t *m, const pd_printer_snapshot_t *snap, int target, int64_t now_us)
{
    /* The difference between the target and the shown value. */
    int diff;

    if (target > 100) {
        target = 100;
    }
    if (target < 0) {
        m->prog_shown = -1.0f;
        m->prog_target = -1.0f;
        m->prog_ease = false;
        m->prog_gen = snap->job_gen;
        return -1;
    }

    /* A new job, a first value, or a large jump snaps instead of easing. */
    diff = target - (m->prog_shown < 0.0f ? target : (int)(m->prog_shown + 0.5f));
    if (diff < 0) {
        diff = -diff;
    }
    if (snap->job_gen != m->prog_gen || m->prog_shown < 0.0f || diff > PD_LOGIC_PROGRESS_JUMP) {
        m->prog_shown = (float)target;
        m->prog_target = (float)target;
        m->prog_ease = false;
        m->prog_gen = snap->job_gen;
    } else if (target != (int)m->prog_target) {
        /* A small change eases from the shown value over 300 ms. */
        m->prog_from = m->prog_shown;
        m->prog_target = (float)target;
        m->prog_start_us = now_us;
        m->prog_ease = true;
    }

    if (m->prog_ease) {
        /* Position inside the ease, 0..1. */
        float pos = (float)(now_us - m->prog_start_us) / (float)PD_LOGIC_PROGRESS_EASE_US;
        if (pos >= 1.0f) {
            m->prog_shown = m->prog_target;
            m->prog_ease = false;
        } else if (pos > 0.0f) {
            m->prog_shown = m->prog_from + (m->prog_target - m->prog_from) * pos;
        }
    }
    return (int)(m->prog_shown + 0.5f);
}

/**
 * Resolves what the bar shows this frame, in the documented precedence order: power and standby,
 * boot check, OTA, color test, live printer error, preview, music mode, finished hold, DDP stream,
 * link problem, unknown state, idle music, then the state profile or Custom color. Printer mode
 * with a live link: shows the music profile in place of the idle light. The no-data lights keep
 * precedence.
 */
static void choose_plan(pd_light_model_t *m, const pd_settings_t *cfg, const pd_printer_snapshot_t *snap,
                        const pd_light_cmd_t *cmd, bool standby, size_t stream_count, int64_t now_us,
                        pd_light_plan_t *out)
{
    /* The state reported for the printer status. */
    pd_state_id_t st = PD_ST_IDLE;
    /* True in printer status mode. */
    bool printer_mode = cfg->light.mode == PD_MODE_PRINTER;
    /* True in music mode. */
    bool music_mode = cfg->light.mode == PD_MODE_MUSIC;

    memset(out, 0, sizeof(*out));
    out->kind = PD_PLAN_PROFILE;
    out->brightness = 100;
    out->gain = 255;

    /* The state follows the live error flag, the hold, and the phase. A dead link shows idle. */
    st = resolve_state(cfg, snap, m->hold);
    out->state = st;

    /* Power off and standby win over every pattern. */
    if (!cfg->light.power || standby) {
        out->kind = PD_PLAN_BLACK;
        return;
    }
    /* The boot check runs once, for 1.5 s from the first rendered frame. A powered-off boot skipped it. */
    if (m->boot_started && !m->boot_skip && now_us - m->boot_start_us < PD_LOGIC_BOOT_US) {
        out->kind = PD_PLAN_BOOT;
        out->gain = PD_LOGIC_DIAG_GAIN;
        out->state = PD_ST_IDLE;
        out->boot_us = now_us - m->boot_start_us;
        return;
    }
    /* OTA and the channel-order test are diagnostics. */
    if (cmd->ota) {
        out->kind = PD_PLAN_OTA;
        out->gain = PD_LOGIC_DIAG_GAIN;
        return;
    }
    if (cmd->color_test) {
        out->kind = PD_PLAN_COLOR_TEST;
        out->gain = PD_LOGIC_DIAG_GAIN;
        return;
    }
    /* A live error exists only in printer mode. It wins over a preview, the finished hold, and idle music. */
    if (printer_mode && st == PD_ST_ERROR) {
        out->kind = PD_PLAN_ERROR;
        out->profile = &cfg->light.state[PD_ST_ERROR];
        out->brightness = cfg->light.state[PD_ST_ERROR].brightness;
        out->state = PD_ST_ERROR;
        return;
    }
    if (cmd->preview) {
        out->profile = &cfg->light.state[cmd->preview_state];
        out->brightness = out->profile->brightness;
        out->state = cmd->preview_state;
        return;
    }
    /* Music mode has no printer source, so it shows no error. It follows the microphone and has no standby. */
    if (music_mode) {
        out->kind = PD_PLAN_MUSIC;
        out->brightness = cfg->light.music.brightness;
        out->state = PD_ST_IDLE;
        return;
    }
    if (printer_mode && st == PD_ST_FINISHED) {
        out->profile = &cfg->light.state[PD_ST_FINISHED];
        out->brightness = cfg->light.state[PD_ST_FINISHED].brightness;
        out->state = PD_ST_FINISHED;
        return;
    }
    /* A received DDP frame drives the bar. It keeps only the master brightness. */
    if (cfg->printer.source == PD_SRC_DDP && stream_count > 0) {
        out->kind = PD_PLAN_STREAM;
        out->state = PD_ST_IDLE;
        return;
    }
    /* A lost printer link shows the problem light: dim magenta breathing. */
    if (printer_mode && (snap->link == PD_LINK_OFFLINE || snap->link == PD_LINK_AUTH_FAILED ||
                         snap->link == PD_LINK_STALE)) {
        out->profile = &k_problem_profile;
        out->brightness = k_problem_profile.brightness;
        out->state = PD_ST_IDLE;
        return;
    }
    /* A link that is still connecting, or an unknown phase, shows the dim blue breathing. */
    if (printer_mode && (snap->link != PD_LINK_LIVE || snap->phase == PD_PHASE_UNKNOWN)) {
        out->profile = &k_unknown_profile;
        out->brightness = k_unknown_profile.brightness;
        out->state = PD_ST_IDLE;
        return;
    }
    /* Idle music replaces the idle and no-data lights of printer mode with the music render. */
    if (printer_mode && cfg->light.idle_music && st == PD_ST_IDLE) {
        out->kind = PD_PLAN_MUSIC;
        out->brightness = cfg->light.music.brightness;
        out->state = PD_ST_IDLE;
        return;
    }
    /* A known printer phase uses its own profile; finished and failed fall back to idle. */
    if (printer_mode) {
        out->profile = &cfg->light.state[st];
        out->brightness = cfg->light.state[st].brightness;
        return;
    }
    /* Manual mode (My color) uses the manual profile. It exists only without a printer source. */
    out->profile = &cfg->light.manual;
    out->brightness = cfg->light.manual.brightness;
    out->state = PD_ST_IDLE;
}

/** Compares two profiles field by field. Padding bytes never compare. */
static bool profile_equal(const pd_profile_t *a, const pd_profile_t *b)
{
    return a->fx == b->fx && a->color.r == b->color.r && a->color.g == b->color.g &&
           a->color.b == b->color.b && a->brightness == b->brightness && a->speed == b->speed &&
           a->speed_fan == b->speed_fan && a->fill == b->fill && a->rest.r == b->rest.r &&
           a->rest.g == b->rest.g && a->rest.b == b->rest.b;
}

/** Compares two music profiles field by field. Padding bytes never compare. */
static bool music_equal(const pd_music_t *a, const pd_music_t *b)
{
    return a->fx == b->fx && a->color.r == b->color.r && a->color.g == b->color.g &&
           a->color.b == b->color.b && a->palette == b->palette && a->brightness == b->brightness &&
           a->speed == b->speed && a->sensitivity == b->sensitivity;
}

void pd_light_cmd_expire(pd_light_model_t *m, const pd_settings_t *cfg, const pd_printer_snapshot_t *snap,
                         pd_light_cmd_t *cmd, int64_t now_us)
{
    /* True when a running preview has to end because the job changed or a live error appeared. */
    bool cancel_preview;

    if (m == NULL || cfg == NULL || snap == NULL || cmd == NULL) {
        return;
    }
    /* A new job, or a live error in printer mode, ends a running preview. */
    cancel_preview = snap->job_gen != m->pv_gen_seen ||
                     (cfg->light.mode == PD_MODE_PRINTER && live_error(snap) && !m->pv_error_seen);
    m->pv_gen_seen = snap->job_gen;
    m->pv_error_seen = live_error(snap);

    /* Drop an expired or cancelled preview and an expired color test before choosing the frame. */
    if (cmd->preview && (cancel_preview || now_us >= cmd->preview_until_us)) {
        cmd->preview = false;
    }
    if (cmd->color_test && now_us >= cmd->color_test_until_us) {
        cmd->color_test = false;
    }
}

void pd_light_step(pd_light_model_t *m, const pd_light_inputs_t *in, int64_t now_us, pd_light_out_t *out)
{
    /* The frame decision of this step. */
    pd_light_plan_t plan;
    /* The eased job progress, -1 when unknown. */
    int progress;
    /* True while standby is active. */
    bool standby;
    /* True when the frame source changed since the previous step. */
    bool changed;

    if (m == NULL || in == NULL || in->cfg == NULL || in->snap == NULL || out == NULL) {
        return;
    }
    /* The boot check starts on the first step. A powered-off boot skips the check for good. */
    if (!m->boot_started) {
        m->boot_started = true;
        m->boot_start_us = now_us;
        m->boot_skip = !in->cfg->light.power;
    }

    update_hold(m, in->cfg, in->snap, now_us);
    standby = update_standby(m, in->cfg, in->snap, &in->cmd, in->activity_us, now_us);
    progress = update_progress(m, in->snap, in->snap->progress, now_us);
    choose_plan(m, in->cfg, in->snap, &in->cmd, standby, in->stream_count, now_us, &plan);

    /* A stale or dead link keeps the last progress, which no longer describes the printer. */
    out->progress = in->snap->link == PD_LINK_LIVE ? progress : -1;

    /* A profile, state, or settings change starts a crossfade unless an error is involved. */
    changed = plan.kind != m->prev.kind || plan.state != m->prev.state ||
              plan.profile != m->prev.profile || in->cfg->light.brightness != m->prev.brightness ||
              in->cfg->light.reverse != m->prev.reverse;
    if (!changed && (plan.kind == PD_PLAN_PROFILE || plan.kind == PD_PLAN_ERROR) && plan.profile != NULL) {
        if (m->prev.profile == NULL || !profile_equal(plan.profile, &m->prev.profile_value)) {
            changed = true;
        }
    }
    if (!changed && plan.kind == PD_PLAN_MUSIC && !music_equal(&in->cfg->light.music, &m->prev.music_value)) {
        changed = true;
    }
    out->fade = !changed ? PD_FADE_KEEP
                         : (plan.kind == PD_PLAN_ERROR || m->prev.kind == PD_PLAN_ERROR ||
                            m->prev.kind == PD_PLAN_NONE)
                               ? PD_FADE_CUT
                               : PD_FADE_START;

    /* The music renderer starts a new stream when the plan enters music mode. */
    out->music_reset = plan.kind == PD_PLAN_MUSIC && m->prev.kind != PD_PLAN_MUSIC;

    m->prev.kind = plan.kind;
    m->prev.state = plan.state;
    m->prev.profile = plan.profile;
    if (plan.profile != NULL) {
        m->prev.profile_value = *plan.profile;
    }
    m->prev.music_value = in->cfg->light.music;
    m->prev.brightness = in->cfg->light.brightness;
    m->prev.reverse = in->cfg->light.reverse;

    /* The microphone runs only while the light shows music. */
    out->want_audio = plan.kind == PD_PLAN_MUSIC;

    out->plan = plan;
    out->standby = standby;
    out->status.power = in->cfg->light.power;
    out->status.standby = standby;
    out->status.state = plan.state;
    out->status.finish_hold = m->hold;
    out->status.preview = in->cmd.preview;
    out->status.preview_state = in->cmd.preview_state;
    out->status.preview_left_s = in->cmd.preview ? seconds_left(in->cmd.preview_until_us, now_us) : 0;
    out->status.color_test = in->cmd.color_test;
    out->status.stream = plan.kind == PD_PLAN_STREAM;
}
