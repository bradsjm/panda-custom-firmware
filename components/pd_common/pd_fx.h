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
    size_t count;     /**< LEDs to render. Clamped to 0..PD_LED_MAX. */
    uint32_t time_ms; /**< Monotonic time in milliseconds. */
    int progress;     /**< Job progress 0..100, or -1 when unknown. */
} pd_fx_params_t;

/** Returns the animation period in milliseconds for a speed value 1..100. */
uint32_t pd_fx_period_ms(uint8_t speed);

/** Renders one profile. A fill profile draws the job progress when the progress is known. */
void pd_fx_render(pd_fx_frame_t *out, const pd_profile_t *profile, const pd_fx_params_t *params);

/** Renders a progress bar: full pixels, one partial boundary pixel, then the rest color. */
void pd_fx_fill(pd_fx_frame_t *out, size_t count, pd_rgb_t color, pd_rgb_t rest, int progress);

/** Blends two frames: t 0 gives a, t 255 gives b. */
void pd_fx_crossfade(pd_fx_frame_t *out, const pd_fx_frame_t *a, const pd_fx_frame_t *b, uint8_t t);

/** Applies the gamma 2.2 table to one 8-bit channel value. */
uint8_t pd_fx_gamma(uint8_t value);

/** Scales a frame down so its estimated LED current stays within budget_ma. */
void pd_fx_limit(pd_fx_frame_t *out, uint16_t budget_ma);
