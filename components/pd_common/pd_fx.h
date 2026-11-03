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
} pd_fx_params_t;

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
 * Renders one profile. A fill profile draws the job progress when the progress is known, except for
 * the two temperature effects, which ignore fill.
 */
void pd_fx_render(pd_fx_frame_t *out, const pd_profile_t *profile, const pd_fx_params_t *params);

/** Caller-owned state of the music renderer. Zero it on entry to music mode. */
typedef struct {
    uint16_t env_q8;       /**< Envelope after sensitivity, 0..255 in 1/256 steps. */
    uint16_t flash_q8;     /**< Beat flash level, 0..255 in 1/256 steps. */
    uint16_t peak_q8;      /**< Peak mark of the level effect, 0..255 in 1/256 steps. */
    uint16_t peak_hold_ms; /**< Milliseconds left in the peak hold. */
    uint32_t beat_seq;     /**< Beat sequence of the previous frame. */
    uint32_t last_ms;      /**< Render time of the previous frame. */
    uint8_t hue_offset;    /**< Hue rotation of the beat flash, 0..255. */
    bool beat_seen;        /**< True after the first beat flash since the reset. */
    bool primed;           /**< True when the state holds a previous frame. */
} pd_fx_music_state_t;

/**
 * Renders one music frame from the latest sound features. The caller owns the state and zeroes it
 * on entry to music mode. The renderer applies the sensitivity scale, then an envelope with an
 * immediate attack and a release of about 1.5 s at speed 1 and 80 ms at speed 100. Without a live
 * input the whole bar shows the dim base glow of the profile color.
 */
void pd_fx_music(pd_fx_frame_t *out, size_t count, const pd_music_t *m, const pd_audio_level_t *in,
                 uint32_t now_ms, pd_fx_music_state_t *st);

/** Renders a progress bar: full pixels, one partial boundary pixel, then the rest color. */
void pd_fx_fill(pd_fx_frame_t *out, size_t count, pd_rgb_t color, pd_rgb_t rest, int progress);

/** Blends two frames: t 0 gives a, t 255 gives b. */
void pd_fx_crossfade(pd_fx_frame_t *out, const pd_fx_frame_t *a, const pd_fx_frame_t *b, uint8_t t);

/** Applies the gamma 2.2 table to one 8-bit channel value. */
uint8_t pd_fx_gamma(uint8_t value);

/** Scales a frame down so its estimated LED current stays within budget_ma. */
void pd_fx_limit(pd_fx_frame_t *out, uint16_t budget_ma);
