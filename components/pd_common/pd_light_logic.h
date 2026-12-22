/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure light policy: frame decisions without any hardware access.
 *
 * The model holds every policy static that used to live in pd_light.c: the finished-hold and
 * standby clocks, the eased progress, the boot clock, and the crossfade signature of the previous
 * frame. The shell (pd_light.c) owns the strip drivers, the render task, the published frames, and
 * the output pipeline, and calls pd_light_step() once per frame. The unit includes pd.h (as
 * pd_fx.c does) and calls no ESP-IDF or FreeRTOS function, so host tests drive it directly.
 * Owner: light.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pd.h"

/** Longest accepted preview in seconds. Both units use it: the shell validates preview requests. */
#define PD_PREVIEW_MAX_S 60
/** Duration in microseconds of one boot-check wipe, 500 ms. */
#define PD_LOGIC_BOOT_WIPE_US 500000
/** Duration in microseconds of the whole boot check: three wipes, 1.5 s. */
#define PD_LOGIC_BOOT_US (3 * PD_LOGIC_BOOT_WIPE_US)
/** Duration in microseconds in which one boot-check wipe fills the bar, 80 percent of the wipe. */
#define PD_LOGIC_BOOT_FILL_US (PD_LOGIC_BOOT_WIPE_US * 4 / 5)

/** What one frame shows. */
typedef enum {
    PD_PLAN_NONE = 0,   /**< No frame rendered yet. */
    PD_PLAN_BLACK,      /**< Light off: power off or standby. */
    PD_PLAN_BOOT,       /**< Boot check: red, green, and blue wipes. */
    PD_PLAN_OTA,        /**< OTA upload pattern. */
    PD_PLAN_COLOR_TEST, /**< Channel-order test pattern. */
    PD_PLAN_ERROR,      /**< Live printer error profile. */
    PD_PLAN_PROFILE,    /**< One light profile. */
    PD_PLAN_MUSIC,      /**< Music profile driven by the microphone. */
    PD_PLAN_STREAM,     /**< Pixels received from the DDP sender. */
} pd_plan_kind_t;

/** One frame decision. */
typedef struct {
    pd_plan_kind_t kind;             /**< What to render. */
    const pd_profile_t *profile;     /**< Profile to render, NULL for the fixed patterns. */
    pd_state_id_t state;             /**< State reported in the light status. */
    uint8_t brightness;              /**< Profile brightness 0..100. */
    uint8_t gain;                    /**< Extra intensity 0..255 applied after gamma. */
    uint32_t elapsed_ms;            /**< Time in the displayed state, saturated for one-shot animations. */
    int64_t boot_us;                 /**< Time in microseconds since the boot check started; BOOT only. */
} pd_light_plan_t;

/** Commands that other tasks send to the render task. Owned and locked by the shell. */
typedef struct {
    bool preview;                /**< A preview is running. */
    pd_state_id_t preview_state; /**< State shown by the preview. */
    int64_t preview_until_us;    /**< Monotonic time in microseconds when the preview ends. */
    bool color_test;             /**< The channel-order test is running. */
    int64_t color_test_until_us; /**< Monotonic time in microseconds when the color test ends. */
    bool ota;                    /**< OTA upload mode is on. */
} pd_light_cmd_t;

/** How the new frame relates to the previous one. */
typedef enum {
    PD_FADE_KEEP = 0, /**< No source change: a running crossfade continues, else no fade. */
    PD_FADE_CUT,      /**< Source change into or out of an error, or the first frame: no blend. */
    PD_FADE_START,    /**< Ordinary source change: the shell starts a crossfade. */
} pd_light_fade_t;

/** Inputs of one policy step. All pointers stay valid for the call only. */
typedef struct {
    const pd_settings_t *cfg;            /**< Settings copy of this frame. */
    const pd_printer_snapshot_t *snap;   /**< Printer snapshot of this frame. */
    pd_light_cmd_t cmd;                  /**< Command snapshot of this frame, after expiry. */
    int64_t activity_us;                 /**< Last user activity, microseconds (pd_activity_time()). */
    size_t stream_count;                 /**< Pixels in the latest DDP frame, 0 when no stream is active. */
} pd_light_inputs_t;

/** Outputs of one policy step. */
typedef struct {
    pd_light_plan_t plan;      /**< Frame decision of this step. */
    bool standby;              /**< True while standby is active. */
    int progress;              /**< Eased job progress 0..100, or -1 when unknown or the link is dead. */
    pd_light_fade_t fade;      /**< Crossfade decision of this step. */
    bool music_reset;          /**< Start a music effect with empty renderer history. */
    bool want_audio;           /**< True while the plan shows music: the shell runs microphone capture. */
    pd_light_status_t status;  /**< Light status of this step, for the shell to publish. */
} pd_light_out_t;

/** Policy state of the light engine. Zero it with pd_light_model_init() before the first step. */
typedef struct {
    pd_phase_t prev_phase;         /**< Printer phase of the previous step. */
    bool active_seen;              /**< True after an active job was observed. */
    uint32_t active_gen;           /**< Job generation of the last observed active job. */
    bool hold;                     /**< True while the finished hold runs. */
    uint32_t hold_gen;             /**< Job generation of the running finished hold. */
    int64_t hold_start_us;         /**< Monotonic time in microseconds when the finished hold started. */
    uint32_t job_gen_seen;         /**< Job generation seen on the previous step. */
    uint32_t pv_gen_seen;          /**< Job generation of the previous step, cancels a preview on a new job. */
    bool pv_error_seen;            /**< True when the previous step showed a live printer error. */
    bool prev_power;               /**< Master power value seen on the previous step. */
    int64_t awake_us;              /**< Monotonic time of the last wake trigger: activity, job, or power change. */
    float prog_shown;              /**< Eased progress value, -1 when unknown. */
    float prog_target;             /**< Target progress of the running ease. */
    float prog_from;               /**< Start value of the running ease. */
    bool prog_ease;                /**< True while the progress ease runs. */
    int64_t prog_start_us;         /**< Monotonic time in microseconds when the progress ease started. */
    uint32_t prog_gen;             /**< Job generation that the shown progress value belongs to. */
    bool boot_started;             /**< True after the first step, when the boot check clock started. */
    bool boot_skip;                /**< True when the boot check is skipped because the bar booted powered off. */
    int64_t state_start_us;        /**< Start of the displayed state, including previews. */
    int64_t boot_start_us;         /**< Monotonic time in microseconds of the first step. */
    struct {
        pd_plan_kind_t kind;       /**< Plan kind of the previous step. */
        pd_state_id_t state;       /**< Reported state of the previous step. */
        const pd_profile_t *profile; /**< Profile pointer of the previous step, NULL for fixed patterns. */
        pd_profile_t profile_value;  /**< Resolved profile value of the previous step. */
        pd_music_t music_value;      /**< Music profile value of the previous step. */
        uint8_t brightness;          /**< Master brightness of the previous step. */
        bool reverse;                /**< Reverse flag of the previous step. */
    } prev;                          /**< Crossfade signature of the previous step. */
} pd_light_model_t;

/** Zeroes the model. The eased progress starts unknown (shown and target -1). */
void pd_light_model_init(pd_light_model_t *m);

/**
 * Keeps the light fields of a settings copy inside the hardware limits. Without a microphone,
 * music mode and idle music never render, so manual mode takes over. has_audio replaces the
 * shell's audio presence test, so this function needs no product descriptor.
 */
void pd_light_sanitize(pd_settings_t *cfg, bool has_audio);

/**
 * Ends an expired or cancelled command before the frame decision. A new job or a new live error
 * in printer mode cancels a running preview; deadlines end the preview and the color test. Updates
 * pv_gen_seen and pv_error_seen. The shell calls it under its command lock and copies the result.
 */
void pd_light_cmd_expire(pd_light_model_t *m, const pd_settings_t *cfg, const pd_printer_snapshot_t *snap,
                         pd_light_cmd_t *cmd, int64_t now_us);

/**
 * Runs one policy step: on the first call starts the boot clock, then the hold, standby, and
 * progress updates, then the frame decision. progress is the eased value when the printer link is
 * live, else -1, so a preview on a dead link never shows a stale value. fade compares the new plan
 * against the previous crossfade signature: only a plan, profile, music, brightness, or reverse
 * change starts or cuts a fade, so a logo, Wi-Fi, HA, hostname, setup_done, or inactive-profile
 * edit keeps the frame. music_reset is true on music entry and effect switches. want_audio is
 * true exactly while the plan shows music. status carries the standby, hold, command, and stream state.
 */
void pd_light_step(pd_light_model_t *m, const pd_light_inputs_t *in, int64_t now_us, pd_light_out_t *out);
