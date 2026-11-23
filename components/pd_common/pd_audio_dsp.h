/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Sound feature extraction for music mode.
 * Owner: audio. Contract: pd.h "Audio input".
 *
 * The module is pure C with the C standard library only, so the host tests can build it without
 * ESP-IDF. It uses integer math only: the ESP32-C3 has no FPU. One call analyzes one 256-frame
 * interleaved stereo block and uses the left slot, because both slots carry the same microphone
 * signal on the V1 hardware.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Frames in one analyzed block: 16 ms at 16 kHz. */
#define PD_AUDIO_DSP_BLOCK_FRAMES 256

/** Block bass energies kept for the beat average: 63 blocks is about 1 s. */
#define PD_AUDIO_DSP_AVG_BLOCKS 63

/** Sound features produced from one block. */
typedef struct {
    uint8_t level;     /**< Sound level after automatic gain and the noise gate, on a square-root (perceptual) scale, 0..255. */
    uint32_t beat_seq; /**< Number of beats detected since pd_audio_dsp_init(). */
} pd_audio_dsp_result_t;

/** Analysis state of one capture session. */
typedef struct {
    uint32_t floor;                           /**< Adaptive noise floor in RMS sample units. */
    uint32_t reference;                       /**< Automatic-gain reference in RMS sample units. */
    int32_t bass_state;                       /**< One-pole low-pass state of the bass path, Q4: 16 times the sample units. */
    uint32_t bass_hist[PD_AUDIO_DSP_AVG_BLOCKS]; /**< Ring of recent block bass energies. */
    uint64_t bass_sum;                        /**< Sum of the valid entries in bass_hist. */
    uint8_t bass_pos;                         /**< Next write position in bass_hist. */
    uint8_t bass_count;                       /**< Number of valid entries in bass_hist. */
    uint8_t beat_wait;                        /**< Blocks left before another beat is accepted. */
    uint32_t beat_seq;                        /**< Beats detected since pd_audio_dsp_init(). */
} pd_audio_dsp_t;

/** Returns the integer square root of value, rounded down. */
uint32_t pd_audio_dsp_isqrt(uint64_t value);

/** Clears every analysis value, including the beat counter. Call once before the first block. */
void pd_audio_dsp_init(pd_audio_dsp_t *dsp);

/** Clears the analysis values but keeps beat_seq, so a render task sees a monotonic counter. */
void pd_audio_dsp_reset(pd_audio_dsp_t *dsp);

/**
 * Analyzes one block of 256 interleaved stereo frames and writes the level and beat counter.
 * dsp must come from pd_audio_dsp_init() or pd_audio_dsp_reset(); out must not be NULL.
 */
void pd_audio_dsp_process(pd_audio_dsp_t *dsp, const int16_t *block, pd_audio_dsp_result_t *out);
