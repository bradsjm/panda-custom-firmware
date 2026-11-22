/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * LED strip driver, render task, and the light state machine.
 *
 * See pd.h for the contract and docs/DESIGN.md section 7 for the behavior. Only the render
 * task talks to the strip driver, so the strip calls never need a lock. The mutex protects the
 * command block, the published status, and the published frames, which other tasks read and write.
 * A product with a logo string drives it from the same task as a second strip. See pd.h "Light".
 */
#include "pd.h"

#include <math.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "led_strip.h"

#include "pd_fx.h"

/** Log tag for this module. */
static const char *TAG = "ps_light";

/** Render rate in frames per second. */
#define PD_LIGHT_FPS 30
/** Render period in milliseconds; 33 ms is close to 30 frames per second. */
#define PD_LIGHT_FRAME_MS 33
/** Crossfade duration in microseconds for an ordinary change. */
#define PD_FADE_US 400000
/** Duration in microseconds of the progress ease. */
#define PD_PROGRESS_EASE_US 300000
/** Duration in microseconds of the channel-order color test, 15 s. */
#define PD_COLOR_TEST_US (15 * 1000000LL)
/** Longest accepted preview in seconds. */
#define PD_PREVIEW_MAX_S 60
/** RMT symbols of the ring channel when it is the only strip: two memory blocks on the ESP32-C3. */
#define PD_RMT_SYMBOLS_SOLO 64
/**
 * RMT symbols per channel when the product has a logo strip too. One ESP32-C3 TX memory block holds
 * 48 symbols, and 64 symbols take two blocks, so a second TX channel could fail to allocate. The stock
 * Jetpack firmware uses 48 on both channels.
 */
#define PD_RMT_SYMBOLS_PAIR 48
/** Intensity of the diagnostic patterns, 20 percent of full scale. */
#define PD_DIAG_GAIN 51
/** Largest progress jump that eases instead of snapping, in percent. */
#define PD_PROGRESS_JUMP 25
/** Duration in microseconds of one boot-check wipe, 500 ms. */
#define PD_BOOT_WIPE_US 500000
/** Duration in microseconds of the whole boot check: three wipes, 1.5 s. */
#define PD_BOOT_US (3 * PD_BOOT_WIPE_US)
/** Duration in microseconds in which one boot-check wipe fills the bar, 80 percent of the wipe. */
#define PD_BOOT_FILL_US (PD_BOOT_WIPE_US * 4 / 5)

/** What one frame shows. */
typedef enum {
    PLAN_NONE = 0,   /**< No frame rendered yet. */
    PLAN_BLACK,      /**< Light off: power off or standby. */
    PLAN_BOOT,       /**< Boot check: red, green, and blue wipes. */
    PLAN_OTA,        /**< OTA upload pattern. */
    PLAN_COLOR_TEST, /**< Channel-order test pattern. */
    PLAN_ERROR,      /**< Live printer error profile. */
    PLAN_PROFILE,    /**< One light profile. */
    PLAN_MUSIC,      /**< Music profile driven by the microphone. */
    PLAN_STREAM,     /**< Pixels received from the DDP sender. */
} plan_kind_t;

/** One frame decision. */
typedef struct {
    plan_kind_t kind;            /**< What to render. */
    const pd_profile_t *profile; /**< Profile to render, NULL for the fixed patterns. */
    pd_state_id_t state;         /**< State reported in the light status. */
    uint8_t brightness;          /**< Profile brightness 0..100. */
    uint8_t gain;                /**< Extra intensity 0..255 applied after gamma. */
    uint32_t cfg_ver;            /**< Settings version that produced the profile. */
    int64_t boot_us;             /**< Time in microseconds since the boot check started; PLAN_BOOT only. */
} plan_t;

/** Commands that other tasks send to the render task. */
typedef struct {
    bool preview;                /**< A preview is running. */
    pd_state_id_t preview_state; /**< State shown by the preview. */
    int64_t preview_until_us;    /**< esp_timer time when the preview ends. */
    bool color_test;             /**< The channel-order test is running. */
    int64_t color_test_until_us; /**< esp_timer time when the color test ends. */
    bool ota;                    /**< OTA upload mode is on. */
} light_cmd_t;

/** Serializes the command block, the published status, and the published frame. */
static SemaphoreHandle_t s_lock;
/** LED strip driver handle. Created once by pd_light_start(). */
static led_strip_handle_t s_strip;
/** Render task handle. */
static TaskHandle_t s_task;
/** Commands from other tasks. Protected by s_lock. */
static light_cmd_t s_cmd;
/** Status copy returned by pd_light_status(). Protected by s_lock. */
static pd_light_status_t s_status;
/** Frame returned by pd_light_frame(), before gamma and the channel order. Protected by s_lock. */
static pd_fx_frame_t s_pub_frame;
/** Set by pd_light_apply() to reload the settings on the next frame. Protected by s_lock. */
static bool s_reload;

/** Settings copy used for every frame. Only the render task reads and writes it. */
static pd_settings_t s_cfg;
/** Settings version that s_cfg reflects. */
static uint32_t s_cfg_ver;
/** Printer snapshot of the current frame. */
static pd_printer_snapshot_t s_snap;
/** Previous printer phase, used to spot the transition to finished. */
static pd_phase_t s_prev_phase;
/** True after an active job was observed. */
static bool s_active_seen;
/** Job generation of the last observed active job. */
static uint32_t s_active_gen;
/** True while the finished hold runs. */
static bool s_hold;
/** Job generation of the running finished hold. */
static uint32_t s_hold_gen;
/** esp_timer time in microseconds when the finished hold ends. */
static int64_t s_hold_end_us;
/** Job generation seen on the previous frame. */
static uint32_t s_job_gen_seen;
/** Job generation of the previous frame, used to cancel a preview when a new job starts. */
static uint32_t s_pv_gen_seen;
/** True when the previous frame showed a live printer error, used to cancel a preview when one appears. */
static bool s_pv_error_seen;
/** Master power value seen on the previous frame. */
static bool s_prev_power;
/** esp_timer time in microseconds of the last wake trigger: activity, job, or power change. */
static int64_t s_awake_us;
/** Eased progress value shown by fill effects, -1 when unknown. */
static float s_prog_shown;
/** Target progress of the running ease. */
static float s_prog_target;
/** Start value of the running ease. */
static float s_prog_from;
/** True while the progress ease runs. */
static bool s_prog_ease;
/** esp_timer time in microseconds when the progress ease started. */
static int64_t s_prog_start_us;
/** Job generation that the shown progress value belongs to. */
static uint32_t s_prog_gen;
/** Frame after the fade, before gamma. */
static pd_fx_frame_t s_frame;
/** Frame held during a crossfade. */
static pd_fx_frame_t s_fade_from;
/** True while a crossfade runs. */
static bool s_fade_active;
/** esp_timer time in microseconds when the crossfade started. */
static int64_t s_fade_start_us;
/** Output frame of the previous write: after gamma, brightness, gain, and reverse, before the current limit. */
static pd_fx_frame_t s_out;
/** Output frame held during a crossfade, in the same output space as s_out. */
static pd_fx_frame_t s_out_from;
/** Plan of the previous frame, used to detect a change. */
static plan_t s_prev_plan;
/** Animation clock of the rendered profile. Keeps the effect position when the effective speed changes. */
static pd_fx_clock_t s_anim_clock;
/** Profile that the animation clock followed on the previous frame, NULL when none. */
static const pd_profile_t *s_anim_profile;
/** Music renderer state. Reset when the plan enters music mode. */
static pd_fx_music_state_t s_music_state;
/** Sound features read once at the start of each frame. */
static pd_audio_level_t s_audio;
/** Driver arguments last written to the strip. */
static pd_rgb_t s_tx[PD_LED_MAX];
/** Pixel count of s_tx, 0 when the next frame must refresh the strip. */
static size_t s_tx_count;
/** True when pixels past the configured count must be written dark once. */
static bool s_clear_tail;
/** True after the first rendered frame, when the boot check clock started. */
static bool s_boot_started;
/** True when the boot check is skipped because the bar booted powered off. */
static bool s_boot_skip;
/** esp_timer time in microseconds of the first rendered frame. */
static int64_t s_boot_start_us;
/** Latest received DDP frame, copied once per frame. Only the render task reads and writes it. */
static pd_rgb_t s_stream_px[PD_LED_MAX];
/** Number of pixels in s_stream_px, 0 when no stream is active. */
static size_t s_stream_count;

/** Logo LED strip driver handle. NULL without a logo or when its driver could not start. */
static led_strip_handle_t s_logo_strip;
/** Frame returned by pd_light_logo_frame(), before gamma and the channel order. Protected by s_lock. */
static pd_fx_frame_t s_pub_logo;
/** Animation clock of the logo effect. Keeps the effect position when the logo speed changes. */
static pd_fx_clock_t s_logo_clock;
/** Logo frame of this frame after effects, before gamma. Only the render task reads and writes it. */
static pd_fx_frame_t s_logo_frame;
/** Logo output of this frame: gamma and brightness from render_logo(), then the combined current limit from write_strip(), in place. */
static pd_fx_frame_t s_logo_out;
/** Logo driver arguments last written to the logo strip. */
static pd_rgb_t s_logo_tx[PD_LED_MAX];
/** Pixel count of s_logo_tx, 0 when the next frame must refresh the logo strip. */
static size_t s_logo_tx_count;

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

/** Physical byte position of red, green, and blue for the six color orders. */
static const uint8_t k_order_pos[6][3] = {
    {1, 0, 2}, /**< GRB. */
    {0, 1, 2}, /**< RGB. */
    {1, 2, 0}, /**< BRG. */
    {0, 2, 1}, /**< RBG. */
    {2, 0, 1}, /**< GBR. */
    {2, 1, 0}, /**< BGR. */
};

/** Keeps the light fields of a settings copy inside the hardware limits. */
static void sanitize_settings(pd_settings_t *cfg)
{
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
    if (cfg->light.current_ma < 100) {
        cfg->light.current_ma = 100;
    }
    if (cfg->light.current_ma > 1200) {
        cfg->light.current_ma = 1200;
    }
    /* An unknown channel order falls back to the stock order. */
    if (cfg->light.color_order > PD_ORDER_BGR) {
        cfg->light.color_order = PD_ORDER_GRB;
    }
    /* Without a microphone, music mode and idle music never render. Manual mode takes over. */
    if (!pd_product()->audio) {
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

/** Compares two light status copies field by field. */
static bool status_equal(const pd_light_status_t *a, const pd_light_status_t *b)
{
    return a->power == b->power && a->standby == b->standby && a->state == b->state &&
           a->finish_hold == b->finish_hold && a->preview == b->preview &&
           a->preview_state == b->preview_state && a->preview_left_s == b->preview_left_s &&
           a->color_test == b->color_test && a->stream == b->stream;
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

/** Reloads the settings copy when pd_light_apply() or a settings change asked for it. */
static void reload_settings(void)
{
    /* The settings version that is current now. */
    uint32_t ver = pd_settings_version();
    /* True when the settings must be copied again. */
    bool due;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    due = s_reload || ver != s_cfg_ver;
    s_reload = false;
    xSemaphoreGive(s_lock);
    if (!due) {
        return;
    }

    /* Copy the settings without the light lock; pd_settings_get takes its own lock. */
    pd_settings_t cfg;
    pd_settings_get(&cfg);
    sanitize_settings(&cfg);

    /* A different pixel count invalidates the frame that is on the strip. */
    if (cfg.light.led_count != s_cfg.light.led_count) {
        s_tx_count = 0;
        /* The driver sends its whole buffer, so pixels past a smaller count must be cleared. */
        s_clear_tail = true;
    }
    s_cfg = cfg;
    s_cfg_ver = ver;
    ESP_LOGD(TAG, "settings v%u: %u LEDs, brightness %u, %u mA", (unsigned)ver,
             (unsigned)cfg.light.led_count, (unsigned)cfg.light.brightness, (unsigned)cfg.light.current_ma);
}

/** Returns true when the printer reports an error over a live link. A retained error of a dead link does not count. */
static bool live_error(void)
{
    return s_snap.link == PD_LINK_LIVE && s_snap.error;
}

/**
 * Margin in deg C by which a heater must be below its target to count as heating. A smaller gap is
 * normal control ripple around a reached target.
 */
static const float k_heating_margin_c = 5.0f;

/**
 * Returns true when one heater is heating: its actual temperature and target are known, the target
 * is above the cold point, and the heater is more than the margin below the target.
 */
static bool heater_heating(float actual, float target, float cold)
{
    return !isnan(actual) && !isnan(target) && target > cold && target - actual > k_heating_margin_c;
}

/** Returns true when the nozzle or the bed of the current snapshot is heating. */
static bool printer_heating(void)
{
    return heater_heating(s_snap.nozzle, s_snap.nozzle_target, PD_FX_NOZZLE_COLD_C) ||
           heater_heating(s_snap.bed, s_snap.bed_target, PD_FX_BED_COLD_C);
}

/**
 * Resolves the state that the printer mode shows this frame. Only a live link shows an error, the
 * finished hold, or a phase. The preparing phase shows heating while a heater is heating. Without a
 * live link the unknown indication shows, which reports idle.
 */
static pd_state_id_t resolve_state(void)
{
    if (s_cfg.light.mode != PD_MODE_PRINTER || s_snap.link != PD_LINK_LIVE) {
        return PD_ST_IDLE;
    }
    if (s_snap.error) {
        return PD_ST_ERROR;
    }
    if (s_hold) {
        return PD_ST_FINISHED;
    }
    if (s_snap.phase == PD_PHASE_PREPARING) {
        return printer_heating() ? PD_ST_HEATING : PD_ST_PREPARING;
    }
    if (s_snap.phase == PD_PHASE_PRINTING) {
        return PD_ST_PRINTING;
    }
    if (s_snap.phase == PD_PHASE_PAUSED) {
        return PD_ST_PAUSED;
    }
    return PD_ST_IDLE;
}

/** Tracks the observed active job and the finished hold. */
static void update_hold(int64_t now_us)
{
    /* True while the printer reports an active job. */
    bool active = s_snap.phase == PD_PHASE_PREPARING || s_snap.phase == PD_PHASE_PRINTING ||
                  s_snap.phase == PD_PHASE_PAUSED;

    /* Music and manual modes have no finished hold. */
    if (s_cfg.light.mode != PD_MODE_PRINTER) {
        s_hold = false;
    }

    if (active) {
        s_active_seen = true;
        s_active_gen = s_snap.job_gen;
        /* A running job always ends a hold that belongs to an older job. */
        s_hold = false;
    }

    /* An error, a new job, or the deadline ends the hold. */
    if (s_hold && (live_error() || s_snap.job_gen != s_hold_gen || now_us >= s_hold_end_us)) {
        s_hold = false;
    }

    /* A hold starts only on the change to finished after the same job was seen active. */
    if (s_cfg.light.mode == PD_MODE_PRINTER && !s_hold && s_cfg.light.finish_hold_min > 0 &&
        s_prev_phase != PD_PHASE_FINISHED &&
        s_snap.phase == PD_PHASE_FINISHED && s_active_seen && s_snap.job_gen == s_active_gen &&
        !live_error()) {
        s_hold = true;
        s_hold_gen = s_snap.job_gen;
        s_hold_end_us = now_us + (int64_t)s_cfg.light.finish_hold_min * 60 * 1000000;
        ESP_LOGI(TAG, "finished hold started for %u min", (unsigned)s_cfg.light.finish_hold_min);
    }
    s_prev_phase = s_snap.phase;
}

/**
 * Updates the wake time and returns true when standby is active. Standby needs the resolved light
 * state to be idle: no running job, no hold, no live error, and no preview.
 */
static bool update_standby(const light_cmd_t *cmd, int64_t now_us)
{
    /* The last user activity, in microseconds. */
    int64_t act = pd_activity_time();

    if (act > s_awake_us) {
        s_awake_us = act;
    }
    /* A new job wakes the light. */
    if (s_snap.job_gen != s_job_gen_seen) {
        s_job_gen_seen = s_snap.job_gen;
        s_awake_us = now_us;
    }
    /* A power change wakes the light. */
    if (s_cfg.light.power != s_prev_power) {
        s_prev_power = s_cfg.light.power;
        s_awake_us = now_us;
    }
    /* A running job, a running hold, or a live error keeps the light awake. */
    if (resolve_state() != PD_ST_IDLE) {
        s_awake_us = now_us;
    }

    /* Standby is a printer-mode behavior with a bound printer. */
    if (s_cfg.light.mode != PD_MODE_PRINTER || s_cfg.light.standby_min == 0) {
        return false;
    }
    /* Idle music shows the music render instead of a sleeping idle light. */
    if (s_cfg.light.idle_music) {
        return false;
    }
    /* Only an idle light without a preview sleeps. This includes a finished or failed printer after the hold. */
    if (resolve_state() != PD_ST_IDLE || cmd->preview) {
        return false;
    }
    return now_us - s_awake_us >= (int64_t)s_cfg.light.standby_min * 60 * 1000000;
}

/** Returns the eased progress of this frame, or -1 when the printer reports no progress. */
static int update_progress(int target, int64_t now_us)
{
    /* The difference between the target and the shown value. */
    int diff;

    if (target > 100) {
        target = 100;
    }
    if (target < 0) {
        s_prog_shown = -1.0f;
        s_prog_target = -1.0f;
        s_prog_ease = false;
        s_prog_gen = s_snap.job_gen;
        return -1;
    }

    /* A new job, a first value, or a large jump snaps instead of easing. */
    diff = target - (s_prog_shown < 0.0f ? target : (int)(s_prog_shown + 0.5f));
    if (diff < 0) {
        diff = -diff;
    }
    if (s_snap.job_gen != s_prog_gen || s_prog_shown < 0.0f || diff > PD_PROGRESS_JUMP) {
        s_prog_shown = (float)target;
        s_prog_target = (float)target;
        s_prog_ease = false;
        s_prog_gen = s_snap.job_gen;
    } else if (target != (int)s_prog_target) {
        /* A small change eases from the shown value over 300 ms. */
        s_prog_from = s_prog_shown;
        s_prog_target = (float)target;
        s_prog_start_us = now_us;
        s_prog_ease = true;
    }

    if (s_prog_ease) {
        /* Position inside the ease, 0..1. */
        float pos = (float)(now_us - s_prog_start_us) / (float)PD_PROGRESS_EASE_US;
        if (pos >= 1.0f) {
            s_prog_shown = s_prog_target;
            s_prog_ease = false;
        } else if (pos > 0.0f) {
            s_prog_shown = s_prog_from + (s_prog_target - s_prog_from) * pos;
        }
    }
    return (int)(s_prog_shown + 0.5f);
}

/** Resolves what the bar shows this frame, in the documented precedence order. */
static void choose_plan(const light_cmd_t *cmd, bool standby, int64_t now_us, plan_t *out)
{
    /* The state reported for the printer status. */
    pd_state_id_t st = PD_ST_IDLE;
    /* True in printer status mode. */
    bool printer_mode = s_cfg.light.mode == PD_MODE_PRINTER;
    /* True in music mode. */
    bool music_mode = s_cfg.light.mode == PD_MODE_MUSIC;

    memset(out, 0, sizeof(*out));
    out->kind = PLAN_PROFILE;
    out->brightness = 100;
    out->gain = 255;
    out->cfg_ver = s_cfg_ver;

    /* The state follows the live error flag, the hold, and the phase. A dead link shows idle. */
    st = resolve_state();
    out->state = st;

    /* Power off and standby win over every pattern. */
    if (!s_cfg.light.power || standby) {
        out->kind = PLAN_BLACK;
        return;
    }
    /* The boot check runs once, for 1.5 s from the first rendered frame. A powered-off boot skipped it. */
    if (s_boot_started && !s_boot_skip && now_us - s_boot_start_us < PD_BOOT_US) {
        out->kind = PLAN_BOOT;
        out->gain = PD_DIAG_GAIN;
        out->state = PD_ST_IDLE;
        out->boot_us = now_us - s_boot_start_us;
        return;
    }
    /* OTA and the channel-order test are diagnostics. */
    if (cmd->ota) {
        out->kind = PLAN_OTA;
        out->gain = PD_DIAG_GAIN;
        return;
    }
    if (cmd->color_test) {
        out->kind = PLAN_COLOR_TEST;
        out->gain = PD_DIAG_GAIN;
        return;
    }
    /* A live error exists only in printer mode. It wins over a preview, the finished hold, and idle music. */
    if (printer_mode && st == PD_ST_ERROR) {
        out->kind = PLAN_ERROR;
        out->profile = &s_cfg.light.state[PD_ST_ERROR];
        out->brightness = s_cfg.light.state[PD_ST_ERROR].brightness;
        out->state = PD_ST_ERROR;
        return;
    }
    if (cmd->preview) {
        out->profile = &s_cfg.light.state[cmd->preview_state];
        out->brightness = out->profile->brightness;
        out->state = cmd->preview_state;
        return;
    }
    /* Music mode has no printer source, so it shows no error. It follows the microphone and has no standby. */
    if (music_mode) {
        out->kind = PLAN_MUSIC;
        out->brightness = s_cfg.light.music.brightness;
        out->state = PD_ST_IDLE;
        return;
    }
    if (printer_mode && st == PD_ST_FINISHED) {
        out->profile = &s_cfg.light.state[PD_ST_FINISHED];
        out->brightness = out->profile->brightness;
        out->state = PD_ST_FINISHED;
        return;
    }
    /* A received DDP frame drives the bar. It keeps only the master brightness. */
    if (s_cfg.printer.source == PD_SRC_DDP && s_stream_count > 0) {
        out->kind = PLAN_STREAM;
        out->state = PD_ST_IDLE;
        return;
    }
    /* A lost printer link shows the problem light: dim magenta breathing. */
    if (printer_mode && (s_snap.link == PD_LINK_OFFLINE || s_snap.link == PD_LINK_AUTH_FAILED ||
                         s_snap.link == PD_LINK_STALE)) {
        out->profile = &k_problem_profile;
        out->brightness = k_problem_profile.brightness;
        out->state = PD_ST_IDLE;
        return;
    }
    /* A link that is still connecting, or an unknown phase, shows the dim blue breathing. */
    if (printer_mode && (s_snap.link != PD_LINK_LIVE || s_snap.phase == PD_PHASE_UNKNOWN)) {
        out->profile = &k_unknown_profile;
        out->brightness = k_unknown_profile.brightness;
        out->state = PD_ST_IDLE;
        return;
    }
    /* Idle music replaces the idle and no-data lights of printer mode with the music render. */
    if (printer_mode && s_cfg.light.idle_music && st == PD_ST_IDLE) {
        out->kind = PLAN_MUSIC;
        out->brightness = s_cfg.light.music.brightness;
        out->state = PD_ST_IDLE;
        return;
    }
    /* A known printer phase uses its own profile; finished and failed fall back to idle. */
    if (printer_mode) {
        out->profile = &s_cfg.light.state[st];
        out->brightness = out->profile->brightness;
        return;
    }
    /* Manual mode (My color) uses the manual profile. It exists only without a printer source. */
    out->profile = &s_cfg.light.manual;
    out->brightness = s_cfg.light.manual.brightness;
    out->state = PD_ST_IDLE;
}

/** Renders the fixed patterns of one plan, or the profile or music frame that the plan selects. */
static void render_plan(pd_fx_frame_t *out, const plan_t *plan, const pd_profile_t *profile,
                        const pd_fx_params_t *params)
{
    /* The pixel count from the settings. */
    size_t n = s_cfg.light.led_count;
    /* The first pixel of the green third of the color test. */
    size_t green_start;
    /* The first pixel of the blue third of the color test. */
    size_t blue_start;

    switch (plan->kind) {
    case PLAN_BLACK:
        out->count = n;
        memset(out->px, 0, n * sizeof(out->px[0]));
        break;
    case PLAN_BOOT: {
        /* Wipe index: 0 red, 1 green, 2 blue. */
        uint32_t wipe = (uint32_t)(plan->boot_us / PD_BOOT_WIPE_US);
        /* Time in microseconds into the current wipe. */
        uint32_t into = (uint32_t)(plan->boot_us % PD_BOOT_WIPE_US);
        /* Fill position of the wipe, capped so the whole bar keeps the color at the end. */
        uint32_t ramp = into < PD_BOOT_FILL_US ? into : PD_BOOT_FILL_US;
        /* Lit pixels of this wipe: at least one, and never past the bar. */
        size_t filled = (size_t)(((uint64_t)ramp * n + (PD_BOOT_FILL_US - 1)) / PD_BOOT_FILL_US);

        if (filled == 0) {
            filled = 1;
        }
        if (filled > n) {
            filled = n;
        }
        out->count = n;
        memset(out->px, 0, n * sizeof(out->px[0]));
        /* The index walks the lit part of the bar. */
        for (size_t i = 0; i < filled; i++) {
            if (wipe == 0) {
                out->px[i].r = 255;
            } else if (wipe == 1) {
                out->px[i].g = 255;
            } else {
                out->px[i].b = 255;
            }
        }
        break;
    }
    case PLAN_OTA:
        /* A dim blue pixel on every other LED shows that an upload is running. */
        out->count = n;
        memset(out->px, 0, n * sizeof(out->px[0]));
        /* The index walks the bar and lights every other pixel. */
        for (size_t i = 0; i < n; i += 2) {
            out->px[i].b = 255;
        }
        break;
    case PLAN_COLOR_TEST:
        /* Red, green, and blue thirds split the bar. */
        out->count = n;
        memset(out->px, 0, n * sizeof(out->px[0]));
        green_start = n / 3;
        blue_start = (n * 2) / 3;
        /* The index walks the bar so each third gets its own channel. */
        for (size_t i = 0; i < n; i++) {
            if (i < green_start) {
                out->px[i].r = 255;
            } else if (i < blue_start) {
                out->px[i].g = 255;
            } else {
                out->px[i].b = 255;
            }
        }
        break;
    case PLAN_MUSIC:
        /* The music renderer runs every frame, because the sound level and beat sequence change. */
        pd_fx_music(out, n, &s_cfg.light.music, &s_audio, params->time_ms, &s_music_state);
        break;
    case PLAN_STREAM: {
        /* Received pixels that fit on the bar. */
        size_t copy = s_stream_count < n ? s_stream_count : n;

        out->count = n;
        memset(out->px, 0, n * sizeof(out->px[0]));
        memcpy(out->px, s_stream_px, copy * sizeof(out->px[0]));
        break;
    }
    case PLAN_ERROR:
    case PLAN_PROFILE:
    default:
        pd_fx_render(out, profile, params);
        break;
    }
}

/** Returns the logo pixel count of the product, 0 without a logo. */
static size_t logo_count(void)
{
    /* The logo hardware of the product, NULL when there is none. */
    const pd_logo_hw_t *logo = pd_product()->logo;

    if (logo == NULL || logo->count == 0) {
        return 0;
    }
    return logo->count < PD_LED_MAX ? logo->count : PD_LED_MAX;
}

/** Returns the RMT symbols per strip channel: PD_RMT_SYMBOLS_PAIR with a logo, PD_RMT_SYMBOLS_SOLO without. */
static uint32_t rmt_symbols(void)
{
    return logo_count() > 0 ? PD_RMT_SYMBOLS_PAIR : PD_RMT_SYMBOLS_SOLO;
}

/** Returns the sum of every channel value of a frame, the basis of the current estimate. */
static uint32_t frame_units(const pd_fx_frame_t *frame)
{
    /* Running sum of the channel values. */
    uint32_t units = 0;

    /* The index walks the valid pixels. */
    for (size_t i = 0; i < frame->count && i < PD_LED_MAX; i++) {
        units += (uint32_t)frame->px[i].r + frame->px[i].g + frame->px[i].b;
    }
    return units;
}

/** Scales every channel of a frame by limit_units / units, the same integer math as pd_fx_limit(). */
static void frame_scale(pd_fx_frame_t *frame, uint32_t limit_units, uint32_t units)
{
    /* The index walks the valid pixels. */
    for (size_t i = 0; i < frame->count && i < PD_LED_MAX; i++) {
        frame->px[i].r = (uint8_t)(((uint32_t)frame->px[i].r * limit_units) / units);
        frame->px[i].g = (uint8_t)(((uint32_t)frame->px[i].g * limit_units) / units);
        frame->px[i].b = (uint8_t)(((uint32_t)frame->px[i].b * limit_units) / units);
    }
}

/**
 * Applies one current limit to the ring and the logo together, both in place. The estimate is the
 * channel sum of both frames against the budget; when it is over, both strings scale by the same
 * factor, so each keeps its colors.
 */
static void limit_strings(pd_fx_frame_t *ring, pd_fx_frame_t *logo)
{
    /* Channel sum of both strings. */
    uint32_t units = frame_units(ring) + frame_units(logo);
    /* Highest channel sum that fits the budget: 20 mA per 255 units in each channel. */
    uint32_t limit_units = ((uint32_t)s_cfg.light.current_ma * 255u) / 20u;

    if (units == 0 || units <= limit_units) {
        return;
    }
    frame_scale(ring, limit_units, units);
    frame_scale(logo, limit_units, units);
}

/**
 * Returns the logical pixel that physical position i shows, for a string of n pixels. A bar maps
 * i to i, or to n-1-i when reversed. A ring is wired anti-clockwise from the top: physical pixel 0
 * is at the top and physical 1 is the next one anti-clockwise. So the default logical order runs
 * clockwise from the top, like the bar from left to right: logical 0 stays on physical 0 and logical
 * i sits on physical (n-i) % n. That map is its own inverse, so the same expression gives the logical
 * pixel of a physical position. A reversed ring uses logical i on physical i, anti-clockwise.
 */
static size_t source_pixel(size_t i, size_t n, bool reverse)
{
    if (pd_product()->ring) {
        return reverse ? i : (n - i) % n;
    }
    return reverse ? n - 1 - i : i;
}

/**
 * Scales one frame with the gamma, brightness, and gain of its plan and applies the reverse flag.
 * During a crossfade it blends that output with the held output frame, so each side keeps its own
 * scaling. Then it applies the current limit and the channel order. fade_t 255 means no crossfade.
 */
static void write_strip(const plan_t *plan, const pd_fx_frame_t *frame, uint8_t fade_t)
{
    /* The frame after gamma, brightness, reverse, the crossfade, and the current limit. */
    pd_fx_frame_t lit;
    /* Master brightness times profile brightness, 0..10000. */
    uint32_t pct = (uint32_t)s_cfg.light.brightness * plan->brightness;
    /* Channel multiplier, 0..255. */
    uint32_t mul = pct * 255u / 10000u;
    /* Driver arguments after the channel-order mapping. */
    pd_rgb_t arg[PD_LED_MAX];
    /* Byte position table of the selected color order. */
    const uint8_t *pos = k_order_pos[s_cfg.light.color_order];
    /* True when the frame keeps the physical order. A bar's color test is never mapped, so its colors always read from the cable end. A ring's color test follows the ring map, which keeps each third contiguous on the wire. */
    bool direct = plan->kind == PLAN_COLOR_TEST && !pd_product()->ring;

    mul = mul * plan->gain / 255u;
    /* A corrupt profile brightness must not wrap the 8-bit channel math. */
    if (mul > 255u) {
        mul = 255u;
    }
    lit.count = frame->count;
    if (plan->kind == PLAN_STREAM) {
        /* Received pixels are display values already, so the master brightness alone scales them. */
        uint32_t master = (uint32_t)s_cfg.light.brightness * 255u / 100u;

        for (size_t i = 0; i < lit.count; i++) {
            /* The source pixel of this output position after the reverse flag and the ring wiring. */
            const pd_rgb_t *in = &frame->px[direct ? i : source_pixel(i, lit.count, s_cfg.light.reverse)];

            lit.px[i].r = (uint8_t)(((uint32_t)in->r * master + 127u) / 255u);
            lit.px[i].g = (uint8_t)(((uint32_t)in->g * master + 127u) / 255u);
            lit.px[i].b = (uint8_t)(((uint32_t)in->b * master + 127u) / 255u);
        }
    } else {
        /* The index walks the frame for the gamma and brightness pass. */
        for (size_t i = 0; i < lit.count; i++) {
            /* The source pixel of this output position after the reverse flag and the ring wiring. */
            const pd_rgb_t *in = &frame->px[direct ? i : source_pixel(i, lit.count, s_cfg.light.reverse)];

            lit.px[i].r = (uint8_t)(((uint32_t)pd_fx_gamma(in->r) * mul + 127u) / 255u);
            lit.px[i].g = (uint8_t)(((uint32_t)pd_fx_gamma(in->g) * mul + 127u) / 255u);
            lit.px[i].b = (uint8_t)(((uint32_t)pd_fx_gamma(in->b) * mul + 127u) / 255u);
        }
    }
    /* During a crossfade, the held output keeps the scaling of the plan that produced it. */
    if (fade_t < 255u && s_out_from.count == lit.count) {
        pd_fx_crossfade(&lit, &s_out_from, &lit, fade_t);
    }
    s_out = lit;
    /* No logo strip: the product has no logo, or its driver failed at boot. The ring then has the whole current budget. */
    if (s_logo_strip == NULL) {
        pd_fx_limit(&lit, s_cfg.light.current_ma);
    } else {
        /* One factor for the ring and the logo; the limited logo stays in s_logo_out for write_logo(). */
        limit_strings(&lit, &s_logo_out);
    }

    /* The index walks the frame for the channel-order pass. */
    for (size_t i = 0; i < lit.count; i++) {
        /* The wire bytes of the pixel before the driver layout. */
        uint8_t wire[3];

        wire[pos[0]] = lit.px[i].r;
        wire[pos[1]] = lit.px[i].g;
        wire[pos[2]] = lit.px[i].b;
        /* The driver is configured for GRB, so byte 0 carries green and byte 1 red. */
        arg[i].r = wire[1];
        arg[i].g = wire[0];
        arg[i].b = wire[2];
    }

    /* Music output is written on every frame; the other plans skip a frame that is already shown. */
    if (plan->kind != PLAN_MUSIC && lit.count == s_tx_count &&
        memcmp(arg, s_tx, lit.count * sizeof(arg[0])) == 0) {
        return;
    }
    /* Pixels past the configured count go dark once after the count changes. */
    if (s_clear_tail) {
        /* True while every tail pixel write has succeeded. */
        bool tail_ok = true;
        /* The index walks the unused tail of the driver buffer. */
        for (size_t i = lit.count; i < PD_LED_MAX; i++) {
            /* Result of one tail pixel write. */
            esp_err_t terr = led_strip_set_pixel(s_strip, i, 0, 0, 0);
            if (terr != ESP_OK) {
                ESP_LOGW(TAG, "tail pixel %u rejected: %s", (unsigned)i, esp_err_to_name(terr));
                tail_ok = false;
                break;
            }
        }
        /* A failed tail write keeps the flag set, so the next frame tries the clear again. */
        if (tail_ok) {
            s_clear_tail = false;
        }
    }
    /* The index walks the strip for the pixel writes. */
    for (size_t i = 0; i < lit.count; i++) {
        /* Result of one pixel write. */
        esp_err_t err = led_strip_set_pixel(s_strip, i, arg[i].r, arg[i].g, arg[i].b);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "pixel %u rejected: %s", (unsigned)i, esp_err_to_name(err));
            return;
        }
    }
    /* Result of the strip refresh. */
    esp_err_t err = led_strip_refresh(s_strip);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "refresh failed: %s", esp_err_to_name(err));
        return;
    }
    memcpy(s_tx, arg, lit.count * sizeof(arg[0]));
    /* A pending tail clear marks the cache empty, so the next frame writes the strip again. */
    s_tx_count = s_clear_tail ? 0 : lit.count;
}

/**
 * Renders the logo of this frame from the logo settings. The logo ignores the master power, standby,
 * printer state, and DDP. It is dark while the OTA pattern or the color test runs. It publishes the
 * effect frame, and leaves the gamma and brightness result in s_logo_out.
 */
static void render_logo(const light_cmd_t *cmd, int64_t now_us)
{
    /* The logo pixel count. */
    size_t n = logo_count();
    /* True when the logo is off or a diagnostic pattern owns the light. */
    bool dark;
    /* The logo profile: effect, color, and speed of the logo settings. */
    pd_profile_t prof;
    /* Effect inputs: no progress and no temperatures. */
    pd_fx_params_t params;
    /* Channel multiplier from the logo brightness, 0..255. */
    uint32_t mul;

    if (n == 0) {
        return;
    }
    dark = !s_cfg.light.logo.power || cmd->ota || cmd->color_test;
    if (dark) {
        s_logo_frame.count = n;
        memset(s_logo_frame.px, 0, n * sizeof(s_logo_frame.px[0]));
        pd_fx_clock_break(&s_logo_clock);
    } else {
        memset(&prof, 0, sizeof(prof));
        prof.fx = s_cfg.light.logo.fx;
        prof.color = s_cfg.light.logo.color;
        prof.brightness = 100;
        prof.speed = pd_fx_effective_speed(s_cfg.light.logo.speed, false, -1);
        params.count = n;
        params.time_ms = pd_fx_clock_tick(&s_logo_clock, (uint32_t)(now_us / 1000), prof.fx, prof.speed);
        params.progress = -1;
        params.nozzle = NAN;
        params.nozzle_target = NAN;
        params.bed = NAN;
        params.bed_target = NAN;
        pd_fx_render(&s_logo_frame, &prof, &params);
    }

    mul = (uint32_t)s_cfg.light.logo.brightness * 255u / 100u;
    s_logo_out.count = s_logo_frame.count;
    /* The index walks the logo for the gamma and brightness pass. */
    for (size_t i = 0; i < s_logo_out.count; i++) {
        s_logo_out.px[i].r = (uint8_t)(((uint32_t)pd_fx_gamma(s_logo_frame.px[i].r) * mul + 127u) / 255u);
        s_logo_out.px[i].g = (uint8_t)(((uint32_t)pd_fx_gamma(s_logo_frame.px[i].g) * mul + 127u) / 255u);
        s_logo_out.px[i].b = (uint8_t)(((uint32_t)pd_fx_gamma(s_logo_frame.px[i].b) * mul + 127u) / 255u);
    }

    /* The UI draws the logo from this copy, before gamma and the channel order. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_pub_logo = s_logo_frame;
    xSemaphoreGive(s_lock);
}

/** Writes the current-limited logo frame (s_logo_out) to the logo strip, in the configured channel order. */
static void write_logo(void)
{
    /* Driver arguments after the channel-order mapping. */
    pd_rgb_t arg[PD_LED_MAX];
    /* Byte position table of the selected color order. */
    const uint8_t *pos = k_order_pos[s_cfg.light.color_order];
    /* Pixel count of the logo frame. */
    size_t n = s_logo_out.count;
    /* Result of the strip refresh. */
    esp_err_t err;

    if (s_logo_strip == NULL || n == 0) {
        return;
    }
    /* The index walks the frame for the channel-order pass. */
    for (size_t i = 0; i < n; i++) {
        /* The wire bytes of the pixel before the driver layout. */
        uint8_t wire[3];

        wire[pos[0]] = s_logo_out.px[i].r;
        wire[pos[1]] = s_logo_out.px[i].g;
        wire[pos[2]] = s_logo_out.px[i].b;
        /* The driver is configured for GRB, so byte 0 carries green and byte 1 red. */
        arg[i].r = wire[1];
        arg[i].g = wire[0];
        arg[i].b = wire[2];
    }
    /* A frame that is already shown needs no refresh. */
    if (n == s_logo_tx_count && memcmp(arg, s_logo_tx, n * sizeof(arg[0])) == 0) {
        return;
    }
    /* The index walks the strip for the pixel writes. */
    for (size_t i = 0; i < n; i++) {
        /* Result of one pixel write. */
        esp_err_t perr = led_strip_set_pixel(s_logo_strip, i, arg[i].r, arg[i].g, arg[i].b);
        if (perr != ESP_OK) {
            ESP_LOGW(TAG, "logo pixel %u rejected: %s", (unsigned)i, esp_err_to_name(perr));
            return;
        }
    }
    err = led_strip_refresh(s_logo_strip);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "logo refresh failed: %s", esp_err_to_name(err));
        return;
    }
    memcpy(s_logo_tx, arg, n * sizeof(arg[0]));
    s_logo_tx_count = n;
}

/** Stores the status of this frame and touches the state version when something changed. */
static void publish_status(bool standby, pd_state_id_t state, bool stream, int64_t now_us)
{
    /* The status built for this frame from the live command block. */
    pd_light_status_t next;
    /* True when the stored status differs from the new one. */
    bool changed;

    memset(&next, 0, sizeof(next));
    xSemaphoreTake(s_lock, portMAX_DELAY);
    next.power = s_cfg.light.power;
    next.standby = standby;
    next.state = state;
    next.finish_hold = s_hold;
    next.preview = s_cmd.preview;
    next.preview_state = s_cmd.preview_state;
    next.preview_left_s = s_cmd.preview ? seconds_left(s_cmd.preview_until_us, now_us) : 0;
    next.color_test = s_cmd.color_test;
    next.stream = stream;
    changed = !status_equal(&s_status, &next);
    if (changed) {
        s_status = next;
    }
    xSemaphoreGive(s_lock);
    if (changed) {
        pd_state_touch();
    }
}

/** Renders, fades, and outputs one frame, then publishes the light status. */
static void render_once(int64_t now_us)
{
    /* Commands copied for the frame decision. */
    light_cmd_t cmd;
    /* True when the frame source changed since the previous frame. */
    bool changed;
    /* The frame decision of this frame. */
    plan_t plan;
    /* Inputs of the effect engine for this frame. */
    pd_fx_params_t params;
    /* The freshly rendered frame before the fade. */
    pd_fx_frame_t target;
    /* True while standby is active. */
    bool standby;
    /* True when a running preview has to end because the job changed or a live error appeared. */
    bool cancel_preview;
    /* The eased job progress, -1 when unknown. */
    int progress;
    /* The profile with the effective speed, rendered for a profile plan. */
    pd_profile_t shown;
    /* The part-cooling fan percent for the speed, -1 unless the link is live and the fan is known. */
    int fan;
    /* Blend weight of the new frame for this frame, 0..254 during a crossfade, 255 without one. */
    uint8_t fade_t = 255;

    reload_settings();
    pd_printer_get(&s_snap);
    /* The sound features are read once per frame, before the plan decision. A product without a microphone has no audio task. */
    if (pd_product()->audio) {
        pd_audio_level(&s_audio);
    } else {
        memset(&s_audio, 0, sizeof(s_audio));
    }
    /* The receiver frame is read once per frame into a static buffer, never on the task stack. */
    s_stream_count = pd_ddp_frame(s_stream_px, PD_LED_MAX);
    /* The boot check starts on the first rendered frame. Safe mode never starts this task, and a
     * powered-off boot skips the check for good. */
    if (!s_boot_started) {
        s_boot_started = true;
        s_boot_start_us = now_us;
        s_boot_skip = !s_cfg.light.power;
    }

    /* A new job, or a live error in printer mode, ends a running preview. */
    cancel_preview = s_snap.job_gen != s_pv_gen_seen ||
                     (s_cfg.light.mode == PD_MODE_PRINTER && live_error() && !s_pv_error_seen);
    s_pv_gen_seen = s_snap.job_gen;
    s_pv_error_seen = live_error();

    /* Drop an expired or cancelled preview and an expired color test before choosing the frame. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_cmd.preview && (cancel_preview || now_us >= s_cmd.preview_until_us)) {
        /* The status follows from the command block when publish_status runs at the end of this frame. */
        s_cmd.preview = false;
    }
    if (s_cmd.color_test && now_us >= s_cmd.color_test_until_us) {
        s_cmd.color_test = false;
    }
    cmd = s_cmd;
    xSemaphoreGive(s_lock);

    update_hold(now_us);
    standby = update_standby(&cmd, now_us);
    progress = update_progress(s_snap.progress, now_us);
    choose_plan(&cmd, standby, now_us, &plan);

    /* The music renderer starts a new stream when the plan enters music mode. */
    if (plan.kind == PLAN_MUSIC && s_prev_plan.kind != PLAN_MUSIC) {
        memset(&s_music_state, 0, sizeof(s_music_state));
    }

    /* A profile, state, or settings change starts a crossfade unless an error is involved. */
    changed = plan.kind != s_prev_plan.kind || plan.state != s_prev_plan.state ||
              plan.profile != s_prev_plan.profile || plan.cfg_ver != s_prev_plan.cfg_ver;
    if (changed) {
        if (plan.kind == PLAN_ERROR || s_prev_plan.kind == PLAN_ERROR ||
            s_prev_plan.kind == PLAN_NONE || s_frame.count != s_cfg.light.led_count) {
            s_fade_active = false;
        } else {
            s_fade_from = s_frame;
            s_out_from = s_out;
            s_fade_start_us = now_us;
            s_fade_active = true;
        }
    }
    s_prev_plan = plan;

    params.count = s_cfg.light.led_count;
    params.time_ms = (uint32_t)(now_us / 1000);
    params.progress = progress;
    /* A stale or dead link keeps the last temperatures, which no longer describe the printer. */
    params.nozzle = s_snap.link == PD_LINK_LIVE ? s_snap.nozzle : NAN;
    params.nozzle_target = s_snap.link == PD_LINK_LIVE ? s_snap.nozzle_target : NAN;
    params.bed = s_snap.link == PD_LINK_LIVE ? s_snap.bed : NAN;
    params.bed_target = s_snap.link == PD_LINK_LIVE ? s_snap.bed_target : NAN;
    memset(&shown, 0, sizeof(shown));
    if ((plan.kind == PLAN_PROFILE || plan.kind == PLAN_ERROR) && plan.profile != NULL) {
        if (pd_product()->fan_gpio >= 0) {
            /* The local PWM measurement, -1 until the first cycle was measured. */
            fan = pd_fan_percent();
        } else {
            /* A stale or dead link keeps the last fan value, which no longer describes the printer. */
            fan = s_snap.link == PD_LINK_LIVE ? s_snap.fan : -1;
        }
        shown = *plan.profile;
        shown.speed = pd_fx_effective_speed(plan.profile->speed, plan.profile->speed_fan, fan);
        /* A different profile keeps the offset but does not align the position. */
        if (plan.profile != s_anim_profile) {
            pd_fx_clock_break(&s_anim_clock);
        }
        s_anim_profile = plan.profile;
        params.time_ms = pd_fx_clock_tick(&s_anim_clock, params.time_ms, shown.fx, shown.speed);
    } else {
        /* A fixed pattern or black frame ends the continuity. */
        pd_fx_clock_break(&s_anim_clock);
        s_anim_profile = NULL;
    }
    render_plan(&target, &plan, &shown, &params);

    /* Blend the frozen frame with the new one for 400 ms. */
    if (s_fade_active) {
        /* Time since the crossfade started, in microseconds. */
        uint32_t elapsed = (uint32_t)(now_us - s_fade_start_us);
        if (elapsed >= PD_FADE_US || s_fade_from.count != target.count) {
            s_fade_active = false;
        } else {
            fade_t = (uint8_t)(elapsed * 255u / PD_FADE_US);
            pd_fx_crossfade(&s_frame, &s_fade_from, &target, fade_t);
        }
    }
    if (!s_fade_active) {
        s_frame = target;
    }

    /* The UI draws the bar from this copy, before gamma and the channel order. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_pub_frame = s_frame;
    xSemaphoreGive(s_lock);

    /* The logo renders first, because the current limit covers the ring and the logo together. */
    render_logo(&cmd, now_us);
    write_strip(&plan, &target, fade_t);
    write_logo();
    publish_status(standby, plan.state, plan.kind == PLAN_STREAM, now_us);
}

/** Render task: draws one frame every 33 ms. */
static void render_task(void *arg)
{
    /* Tick of the previous frame, used for a steady period. */
    TickType_t last = xTaskGetTickCount();

    (void)arg;
    for (;;) {
        render_once(esp_timer_get_time());
        vTaskDelayUntil(&last, pdMS_TO_TICKS(PD_LIGHT_FRAME_MS));
    }
}

/**
 * Creates the logo strip driver on the logo GPIO of the product. Does nothing without a logo. A failed
 * driver is logged and leaves s_logo_strip NULL, so the ring keeps working without the logo.
 */
static void logo_strip_create(void)
{
    /* The logo pixel count, 0 without a logo. */
    size_t n = logo_count();
    /* LED strip configuration: WS2812 on the logo GPIO, GRB on the wire, one pixel per logo LED. */
    led_strip_config_t strip_cfg = {
        .strip_gpio_num = n > 0 ? pd_product()->logo->gpio : -1,
        .max_leds = (uint32_t)n,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags = {.invert_out = 0},
    };
    /* RMT backend configuration, the same as the ring. */
    led_strip_rmt_config_t rmt_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .mem_block_symbols = rmt_symbols(),
        .flags = {.with_dma = 0},
    };
    /* Result of the driver call. */
    esp_err_t err;

    if (n == 0 || s_logo_strip != NULL) {
        return;
    }
    err = led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_logo_strip);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "logo strip init failed: %s", esp_err_to_name(err));
        s_logo_strip = NULL;
    }
}

/** Initializes the strip driver and starts the render task. */
esp_err_t pd_light_start(void)
{
    /* LED strip configuration: WS2812 on the product LED GPIO, GRB on the wire, PD_LED_MAX pixels. */
    led_strip_config_t strip_cfg = {
        .strip_gpio_num = pd_product()->led_gpio,
        .max_leds = PD_LED_MAX,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags = {.invert_out = 0},
    };
    /* RMT backend configuration: 10 MHz, 64 symbols, no DMA. */
    led_strip_rmt_config_t rmt_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .mem_block_symbols = rmt_symbols(),
        .flags = {.with_dma = 0},
    };
    /* The settings copy loaded before the task starts. */
    pd_settings_t cfg;
    /* Result of the driver and task calls. */
    esp_err_t err;

    if (s_strip != NULL) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        ESP_LOGE(TAG, "no memory for the light lock");
        return ESP_ERR_NO_MEM;
    }
    err = led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_strip);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LED strip init failed: %s", esp_err_to_name(err));
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return err;
    }

    /* The logo is optional: a failed logo driver does not stop the ring. */
    logo_strip_create();

    pd_settings_get(&cfg);
    sanitize_settings(&cfg);
    s_cfg = cfg;
    s_cfg_ver = pd_settings_version();
    s_prev_power = cfg.light.power;
    s_awake_us = esp_timer_get_time();
    s_prog_shown = -1.0f;
    s_prog_target = -1.0f;
    s_prog_gen = 0;
    s_pub_frame.count = 0;
    /* The first status is valid before the render task draws its first frame. */
    s_status.power = cfg.light.power;
    s_status.state = PD_ST_IDLE;

    if (xTaskCreate(render_task, "ps_light", 4096, NULL, 4, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "render task create failed");
        if (led_strip_del(s_strip) != ESP_OK) {
            ESP_LOGW(TAG, "strip delete failed");
        }
        if (s_logo_strip != NULL) {
            if (led_strip_del(s_logo_strip) != ESP_OK) {
                ESP_LOGW(TAG, "logo strip delete failed");
            }
            s_logo_strip = NULL;
        }
        vSemaphoreDelete(s_lock);
        s_strip = NULL;
        s_lock = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "strip on GPIO%d, %u pixels, %u fps", pd_product()->led_gpio, (unsigned)cfg.light.led_count,
             (unsigned)PD_LIGHT_FPS);
    if (s_logo_strip != NULL) {
        ESP_LOGI(TAG, "logo strip on GPIO%d, %u pixels", pd_product()->logo->gpio, (unsigned)logo_count());
    }
    return ESP_OK;
}

/** Red channel of the safe-mode pattern: about 10% of full brightness. */
#define PD_SAFE_RED 26
/** Green channel of the safe-mode pattern: amber, with the same 10% scale. */
#define PD_SAFE_GREEN 10
/** Distance in pixels between two lit pixels of the safe-mode pattern. */
#define PD_SAFE_STEP 5

/** Initializes the strip driver and writes one static safe-mode frame, without the render task. */
esp_err_t pd_light_start_safe(void)
{
    /* LED strip configuration, the same as pd_light_start(). */
    led_strip_config_t strip_cfg = {
        .strip_gpio_num = pd_product()->led_gpio,
        .max_leds = PD_LED_MAX,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags = {.invert_out = 0},
    };
    /* RMT backend configuration, the same as pd_light_start(). */
    led_strip_rmt_config_t rmt_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .mem_block_symbols = rmt_symbols(),
        .flags = {.with_dma = 0},
    };
    /* The settings copy that holds the LED count and the color order. */
    pd_settings_t cfg;
    /* Byte position table of the configured color order. */
    const uint8_t *pos;
    /* Wire bytes of one lit pixel, in the configured color order. */
    uint8_t wire[3];
    /* Result of the driver calls. */
    esp_err_t err;

    if (s_strip != NULL) {
        return ESP_OK;
    }
    err = led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_strip);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LED strip init failed: %s", esp_err_to_name(err));
        s_strip = NULL;
        return err;
    }
    pd_settings_get(&cfg);
    sanitize_settings(&cfg);
    pos = k_order_pos[cfg.light.color_order];
    wire[pos[0]] = PD_SAFE_RED;
    wire[pos[1]] = PD_SAFE_GREEN;
    wire[pos[2]] = 0;
    /* The index walks the whole driver buffer, so pixels past the LED count stay dark. */
    for (size_t i = 0; i < PD_LED_MAX; i++) {
        /* True for every fifth logical pixel inside the configured count. A bar ignores the reverse flag here, as before. */
        bool lit = i < cfg.light.led_count &&
                   (source_pixel(i, cfg.light.led_count, pd_product()->ring && cfg.light.reverse) % PD_SAFE_STEP) == 0;

        /* The driver is configured for GRB, so byte 0 carries green and byte 1 red. */
        err = led_strip_set_pixel(s_strip, i, lit ? wire[1] : 0, lit ? wire[0] : 0, lit ? wire[2] : 0);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "pixel %u rejected: %s", (unsigned)i, esp_err_to_name(err));
            return err;
        }
    }
    err = led_strip_refresh(s_strip);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "refresh failed: %s", esp_err_to_name(err));
        return err;
    }
    /* The logo stays dark in safe mode. A failed logo driver does not fail the safe pattern. */
    logo_strip_create();
    if (s_logo_strip != NULL) {
        err = led_strip_clear(s_logo_strip);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "logo clear failed: %s", esp_err_to_name(err));
        }
    }
    ESP_LOGI(TAG, "safe-mode pattern on GPIO%d, %u pixels", pd_product()->led_gpio, (unsigned)cfg.light.led_count);
    return ESP_OK;
}

/** Asks the render task to reload the settings. */
void pd_light_apply(void)
{
    if (s_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_reload = true;
    xSemaphoreGive(s_lock);
}

/** Copies the light status. */
void pd_light_status(pd_light_status_t *out)
{
    if (out == NULL) {
        return;
    }
    if (s_lock == NULL) {
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_lock);
}

/** Starts a one-state preview for 1..60 s. */
esp_err_t pd_light_preview(pd_state_id_t st, uint16_t seconds)
{
    /* esp_timer time when the preview ends. */
    int64_t until;

    if (st >= PD_ST_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (seconds < 1 || seconds > PD_PREVIEW_MAX_S) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    /* A preview is a user action that wakes the light from standby. */
    pd_activity();
    until = esp_timer_get_time() + (int64_t)seconds * 1000000;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cmd.preview = true;
    s_cmd.preview_state = st;
    s_cmd.preview_until_us = until;
    s_cmd.color_test = false;
    /* Show the preview in the status at once, before the next frame runs. */
    s_status.preview = true;
    s_status.preview_state = st;
    s_status.preview_left_s = seconds;
    s_status.color_test = false;
    xSemaphoreGive(s_lock);
    pd_state_touch();
    return ESP_OK;
}

/** Stops a running preview or color test. */
void pd_light_preview_stop(void)
{
    if (s_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cmd.preview = false;
    s_cmd.color_test = false;
    s_status.preview = false;
    s_status.preview_left_s = 0;
    s_status.color_test = false;
    xSemaphoreGive(s_lock);
    pd_state_touch();
}

/** Starts the 15 s red, green, and blue channel-order test. */
esp_err_t pd_light_color_test(void)
{
    /* esp_timer time when the color test ends. */
    int64_t until;

    if (s_lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    /* The test is a user action that wakes the light from standby. */
    pd_activity();
    until = esp_timer_get_time() + PD_COLOR_TEST_US;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cmd.preview = false;
    s_cmd.color_test = true;
    s_cmd.color_test_until_us = until;
    s_status.preview = false;
    s_status.preview_left_s = 0;
    s_status.color_test = true;
    xSemaphoreGive(s_lock);
    pd_state_touch();
    return ESP_OK;
}

/** Shows or hides the OTA upload pattern. */
void pd_light_ota_mode(bool on)
{
    if (s_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cmd.ota = on;
    xSemaphoreGive(s_lock);
}

/** Copies the current effect frame, before gamma and the channel order. */
size_t pd_light_frame(pd_rgb_t *out, size_t max)
{
    /* Number of valid pixels in the published frame. */
    size_t count;

    if (s_lock == NULL) {
        return 0;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    count = s_pub_frame.count;
    if (out != NULL && max > 0) {
        /* Number of pixels the caller can receive. */
        size_t n = count < max ? count : max;
        memcpy(out, s_pub_frame.px, n * sizeof(out[0]));
    }
    xSemaphoreGive(s_lock);
    return count;
}

/** Copies the current logo frame, before gamma and the channel order. Returns 0 without a logo. */
size_t pd_light_logo_frame(pd_rgb_t *out, size_t max)
{
    /* Number of valid pixels in the published logo frame. */
    size_t count;

    if (s_lock == NULL || logo_count() == 0) {
        return 0;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    count = s_pub_logo.count;
    if (out != NULL && max > 0) {
        /* Number of pixels the caller can receive. */
        size_t n = count < max ? count : max;
        memcpy(out, s_pub_logo.px, n * sizeof(out[0]));
    }
    xSemaphoreGive(s_lock);
    return count;
}
