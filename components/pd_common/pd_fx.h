/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure effect engine for the Panda Status light bar.
 *
 * The engine turns one light profile and a time value into an RGB frame. It uses only the C
 * standard library and the shared value types from pd.h, so host tests can build it without
 * ESP-IDF. The only ESP-IDF header that pd.h pulls in is esp_err.h; the host test supplies a
 * one-line stub for it.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pd.h"

/** One rendered frame. Only the first count pixels are valid. */
typedef struct {
    size_t count;            /**< Number of valid pixels, 0..PD_LED_MAX. */
    pd_rgb_t px[PD_LED_MAX]; /**< Pixel colors in logical RGB order. */
} pd_fx_frame_t;

/** Inputs that change from frame to frame. */
typedef struct {
    size_t count;        /**< LEDs to render. Clamped to 0..PD_LED_MAX. */
    uint32_t time_ms;    /**< Animation time in milliseconds: the monotonic time, or a pd_fx_clock_tick() result. */
    int progress;        /**< Job progress 0..100, or -1 when unknown. */
    float nozzle;        /**< Nozzle temperature in deg C, or NAN when unknown. */
    float nozzle_target; /**< Nozzle target temperature in deg C, or NAN when unknown. */
    float bed;           /**< Bed temperature in deg C, or NAN when unknown. */
    float bed_target;    /**< Bed target temperature in deg C, or NAN when unknown. */
    bool ring;           /**< True when the frame is a ring, false for a bar. Used only by theme and dual-heat effects. */
    pd_state_id_t state; /**< Light state of this frame. Used only by theme and logo effects. */
    pd_fx_t theme;       /**< Palette theme for PD_FX_MATCH_THEME; one of the four theme effects. */
    uint32_t elapsed_ms; /**< Saturated milliseconds since entering state, for the finished one-shot. */
} pd_fx_params_t;

/** Cold point of the nozzle in deg C: a target at or below it counts as heater off. */
#define PD_FX_NOZZLE_COLD_C 40.0f
/** Cold point of the bed in deg C: a target at or below it counts as heater off. */
#define PD_FX_BED_COLD_C 25.0f

/** Returns the animation period in milliseconds for a speed value 1..100. */
uint32_t pd_fx_period_ms(uint8_t speed);

/**
 * Returns the speed to render, 1..100. Without speed_fan, or with an unknown fan (fan below 0), it is
 * the profile speed. With speed_fan it rises from the profile speed to 100 as the fan percent rises:
 * speed + (100 - speed) * fan / 100, rounded to the nearest integer. A fan above 100 counts as 100.
 */
uint8_t pd_fx_effective_speed(uint8_t speed, bool speed_fan, int fan);

/**
 * Animation clock that keeps the effect position continuous when the speed changes. The clock maps
 * the monotonic time to an animation time with an offset. Rendering with the animation time instead
 * of the monotonic time gives the same frames as before while the speed stays the same.
 */
typedef struct {
    uint32_t offset_ms; /**< Added to the monotonic time to get the animation time. Wraps like uint32. */
    bool primed;        /**< True when fx and speed hold the values of the previous tick. */
    pd_fx_t fx;         /**< Effect of the previous tick. */
    uint8_t speed;      /**< Effective speed of the previous tick. */
} pd_fx_clock_t;

/** Drops the continuity: the next tick keeps the offset and does not align the position. */
void pd_fx_clock_break(pd_fx_clock_t *clock);

/**
 * Returns the animation time for this frame. When the effect is the same as on the previous tick and
 * the speed changed, the offset first moves so that the position inside the effect cycle keeps its
 * meaning. The cycle is the animation period, or the flash period for the strobe. A strobe position in
 * the lit part stays, and a dark position stays dark, so a speed change never adds a flash.
 * Pass the result as time_ms.
 */
uint32_t pd_fx_clock_tick(pd_fx_clock_t *clock, uint32_t time_ms, pd_fx_t fx, uint8_t speed);

/**
 * Renders one profile. Old effects use only time_ms, progress, and the temperatures; they never read
 * ring, state, theme, or elapsed_ms. Theme effects read ring and state, use the profile fill flag for
 * their own progress mask, and render via the same time scale at every speed. PD_FX_DUAL_HEAT reads
 * the heater inputs and ring. PD_FX_MATCH_THEME reads state and theme; PD_FX_SWEEP and
 * PD_FX_REVEAL use the profile color. A fill profile draws the job progress when the progress is
 * known, except for the new effects and the two temperature effects, which ignore the generic fill.
 */
void pd_fx_render(pd_fx_frame_t *out, const pd_profile_t *profile, const pd_fx_params_t *params);

/** One ring of the rings effect: a wave that leaves the strip center on a beat. */
typedef struct {
    uint32_t birth_ms; /**< Render time when the ring left the center. */
    pd_rgb_t color;    /**< Base color of the ring at birth. */
    uint8_t level;     /**< Ring brightness at birth, 0..255. */
    bool active;       /**< True when the slot has held a ring since the reset. */
} pd_fx_music_ring_t;

/** Caller-owned state of the music renderer. Zero it when starting a music effect. */
typedef struct {
    uint16_t env_q8;       /**< Envelope after sensitivity, 0..255 in 1/256 steps. */
    uint16_t flash_q8;     /**< Beat flash level, 0..255 in 1/256 steps. */
    uint16_t peak_q8;      /**< Peak mark of the level and bloom effects, 0..255 in 1/256 steps. */
    uint16_t peak_hold_ms; /**< Milliseconds left in the peak hold. */
    uint32_t beat_seq;     /**< Beat sequence of the previous frame. */
    uint32_t last_ms;      /**< Render time of the previous frame. */
    uint32_t rng;          /**< xorshift32 state of the spark effect. */
    pd_fx_music_ring_t rings[4]; /**< Ring slots of the rings effect; the next new ring replaces the oldest. */
    uint8_t flow_hist[PD_LED_MAX / 2u + 1u]; /**< Loudness history by distance from the center. */
    uint8_t spark_level[PD_LED_MAX];         /**< Brightness of each spark pixel, 0 when the pixel is empty. */
    int8_t spark_hue[PD_LED_MAX];            /**< Hue offset of each spark pixel, -48..48. */
    uint16_t palette_beats; /**< New beats since the reset, used for the palette hue steps. */
    uint16_t flow_accum;    /**< Flow push accumulator in level-milliseconds. */
    uint8_t ring_next;      /**< Ring slot that the next new ring writes. */
    uint8_t hue_offset;     /**< Palette hue rotation applied to the current frame, 0..255. */
    bool primed;            /**< True when the state holds a previous frame. */
} pd_fx_music_state_t;

/**
 * Renders one music frame from the latest sound features. The caller owns the state and zeroes it
 * on music entry or an effect change. The renderer applies the sensitivity scale, then an envelope with an
 * immediate attack and a release of about 1.5 s at speed 1 and 80 ms at speed 100. The palette
 * rotates the profile hue: fixed keeps it, beat adds 40 wheel steps on each new beat, and rainbow
 * turns once in about 16 s and adds 16 steps on each new beat. Without a live input the whole bar
 * shows the dim base glow of the palette color.
 */
void pd_fx_music(pd_fx_frame_t *out, size_t count, const pd_music_t *m, const pd_audio_level_t *in,
                 uint32_t now_ms, pd_fx_music_state_t *st);

/** Renders a progress bar: full pixels, one partial boundary pixel, then the rest color. */
void pd_fx_fill(pd_fx_frame_t *out, size_t count, pd_rgb_t color, pd_rgb_t rest, int progress);

/** Blends two frames: t 0 gives a, t 255 gives b. */
void pd_fx_crossfade(pd_fx_frame_t *out, const pd_fx_frame_t *a, const pd_fx_frame_t *b, uint8_t t);

/** Applies the gamma 2.2 table to one 8-bit channel value. */
uint8_t pd_fx_gamma(uint8_t value);

/**
 * Scales every frame down by one common factor so the summed estimated LED current stays within
 * budget_ma. A NULL entry is skipped. The frames keep their relative brightness and color.
 */
void pd_fx_limit_many(pd_fx_frame_t *const frames[], size_t count, uint16_t budget_ma);

/** Scales a frame down so its estimated LED current stays within budget_ma. */
void pd_fx_limit(pd_fx_frame_t *out, uint16_t budget_ma);
