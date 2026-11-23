/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Sound feature extraction for music mode.
 * Owner: audio. Contract: pd.h "Audio input".
 *
 * The analysis is integer-only and uses the C standard library only. The block mean is removed once
 * per block, and both the RMS and the bass low-pass see the DC-removed samples, so a codec offset does
 * not reach the beat detector. A noise floor follows quiet blocks, an automatic-gain reference follows
 * loud blocks, and a one-pole low-pass feeds the beat detector.
 */
#include "pd_audio_dsp.h"

#include <string.h>

/** Divisor of the slow noise-floor rise: 1 percent of the floor per block. */
#define DSP_FLOOR_RISE_DIV 100u
/** The floor never rises above this fraction of the gain reference, so a steady tone is not gated. */
#define DSP_FLOOR_CAP_DIV 8u
/** Lowest automatic-gain reference in RMS sample units: room noise is never scaled to full level. */
#define DSP_REF_MIN 512u
/** Right shift of the reference decay: about 5.7 s half-life at 62.5 blocks per second. */
#define DSP_REF_DECAY_SHIFT 9u
/** The gate is this multiple of the noise floor. */
#define DSP_GATE_FACTOR 2u
/** Largest level value. */
#define DSP_LEVEL_MAX 255u
/** Right shift of the bass low-pass: about 160 Hz at 16 kHz. */
#define DSP_BASS_SHIFT 4u
/** Numerator of the beat threshold: 14/10 is 1.4 times the block average. */
#define DSP_BEAT_RATIO_NUM 14u
/** Denominator of the beat threshold. */
#define DSP_BEAT_RATIO_DEN 10u
/** Blocks between beats: 16 blocks is 256 ms, just above the 250 ms minimum. */
#define DSP_BEAT_COOLDOWN 16u

/** Returns the integer square root of value, rounded down. */
uint32_t pd_audio_dsp_isqrt(uint64_t value)
{
    /* Root built from the high bit down. */
    uint64_t root = 0;
    /* Test bit: the highest power of four that is not above value. */
    uint64_t bit = (uint64_t)1 << 62;

    while (bit > value) {
        bit >>= 2;
    }
    while (bit != 0) {
        if (value >= root + bit) {
            value -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)root;
}

/** Returns the RMS of the left slot after removal of the block mean. */
static uint32_t block_rms(const int16_t *block, int32_t mean)
{
    /* Sum of the squared deviations from the mean. */
    uint64_t squares = 0;

    for (size_t i = 0; i < PD_AUDIO_DSP_BLOCK_FRAMES; i++) {
        /* Sample after DC removal. */
        int32_t value = (int32_t)block[i * 2] - mean;

        squares += (uint64_t)((int64_t)value * value);
    }
    return pd_audio_dsp_isqrt(squares / PD_AUDIO_DSP_BLOCK_FRAMES);
}

/**
 * Returns the mean square of the low-passed left slot: the block bass energy.
 * The mean is removed before the filter, so a DC offset cannot feed the bass path or its energy.
 */
static uint32_t bass_energy(pd_audio_dsp_t *dsp, const int16_t *block, int32_t mean)
{
    /* Sum of the squared low-pass samples. */
    uint64_t squares = 0;

    for (size_t i = 0; i < PD_AUDIO_DSP_BLOCK_FRAMES; i++) {
        /* Left sample of the frame after DC removal, in Q4. */
        int32_t value = ((int32_t)block[i * 2] - mean) * 16;

        dsp->bass_state += (value - dsp->bass_state) >> DSP_BASS_SHIFT;
        squares += (uint64_t)((int64_t)dsp->bass_state * dsp->bass_state);
    }
    return (uint32_t)((squares / PD_AUDIO_DSP_BLOCK_FRAMES) >> 8);
}

/** Adds one block energy to the one-second average and returns the average before the add. */
static uint32_t bass_average_push(pd_audio_dsp_t *dsp, uint32_t energy)
{
    /* Average of the valid entries before this block. */
    uint32_t average = dsp->bass_count == 0 ? 0 : (uint32_t)(dsp->bass_sum / dsp->bass_count);

    if (dsp->bass_count == PD_AUDIO_DSP_AVG_BLOCKS) {
        dsp->bass_sum -= dsp->bass_hist[dsp->bass_pos];
    } else {
        dsp->bass_count++;
    }
    dsp->bass_hist[dsp->bass_pos] = energy;
    dsp->bass_sum += energy;
    dsp->bass_pos++;
    if (dsp->bass_pos >= PD_AUDIO_DSP_AVG_BLOCKS) {
        dsp->bass_pos = 0;
    }
    return average;
}

/** Clears every analysis value, including the beat counter. */
void pd_audio_dsp_init(pd_audio_dsp_t *dsp)
{
    memset(dsp, 0, sizeof(*dsp));
}

/** Clears the analysis values but keeps the beat counter. */
void pd_audio_dsp_reset(pd_audio_dsp_t *dsp)
{
    /* Beat counter that must stay monotonic across capture sessions. */
    uint32_t beat_seq = dsp->beat_seq;

    memset(dsp, 0, sizeof(*dsp));
    dsp->beat_seq = beat_seq;
}

/** Analyzes one block and writes the level and beat counter. */
void pd_audio_dsp_process(pd_audio_dsp_t *dsp, const int16_t *block, pd_audio_dsp_result_t *out)
{
    /* Sum of the left samples. */
    int32_t sum = 0;
    /* Block mean of the left slot after DC removal. */
    int32_t mean;
    /* RMS of this block after DC removal. */
    uint32_t rms;
    /* Highest floor allowed for the current reference. */
    uint32_t floor_cap;
    /* Noise gate in RMS sample units. */
    uint32_t gate;
    /* Mean square of the bass path in this block. */
    uint32_t energy;
    /* RMS of the bass path in this block. */
    uint32_t bass_rms;
    /* Bass average over the last second, before this block. */
    uint32_t bass_avg;
    /* Level of this block. */
    uint32_t level = 0;

    for (size_t i = 0; i < PD_AUDIO_DSP_BLOCK_FRAMES; i++) {
        sum += block[i * 2];
    }
    mean = sum / (int32_t)PD_AUDIO_DSP_BLOCK_FRAMES;
    rms = block_rms(block, mean);

    if (rms > dsp->reference) {
        dsp->reference = rms;
    } else {
        dsp->reference -= (dsp->reference - rms) >> DSP_REF_DECAY_SHIFT;
    }
    if (dsp->reference < DSP_REF_MIN) {
        dsp->reference = DSP_REF_MIN;
    }

    floor_cap = dsp->reference / DSP_FLOOR_CAP_DIV;
    if (rms < dsp->floor) {
        dsp->floor = rms;
    } else if (dsp->floor < floor_cap) {
        /* Rise by 1 percent, but by at least one unit, so the floor leaves zero. */
        uint32_t step = dsp->floor / DSP_FLOOR_RISE_DIV;

        if (step == 0) {
            step = 1;
        }
        dsp->floor += step;
        if (dsp->floor > floor_cap) {
            dsp->floor = floor_cap;
        }
    }
    gate = dsp->floor * DSP_GATE_FACTOR;

    if (rms > gate) {
        /* Distance from the gate to the reference. It is positive because reference >= rms. */
        uint32_t span = dsp->reference - gate;
        /* Distance of this block above the gate. */
        uint32_t above = rms - gate;

        level = (uint32_t)(((uint64_t)above * DSP_LEVEL_MAX + span / 2) / span);
        if (level > DSP_LEVEL_MAX) {
            level = DSP_LEVEL_MAX;
        }
        /* A square-root curve maps the linear amplitude ratio to the perceptual scale the effects expect. */
        level = pd_audio_dsp_isqrt((uint64_t)level * DSP_LEVEL_MAX);
    }
    out->level = (uint8_t)level;

    energy = bass_energy(dsp, block, mean);
    bass_rms = pd_audio_dsp_isqrt(energy);
    if (dsp->beat_wait > 0) {
        dsp->beat_wait--;
    }
    bass_avg = bass_average_push(dsp, energy);
    /* Eight earlier blocks settle the filter and the average, so room noise cannot start a beat. */
    if (bass_rms > gate && dsp->bass_count > 8 &&
        (uint64_t)energy * DSP_BEAT_RATIO_DEN > (uint64_t)bass_avg * DSP_BEAT_RATIO_NUM && dsp->beat_wait == 0) {
        dsp->beat_seq++;
        dsp->beat_wait = DSP_BEAT_COOLDOWN;
    }
    out->beat_seq = dsp->beat_seq;
}
