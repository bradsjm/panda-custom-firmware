/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for the pure sound analysis (components/pd_common/pd_audio_dsp.c), the feature
 * extraction described by docs/API.md under "Music effects" and by pd.h "Audio input".
 *
 * Contract: one 256-frame interleaved stereo block at 16 kHz yields a level 0..255 on the perceptual
 * scale after the adaptive noise floor and automatic gain, plus a beat counter. Silence and low room
 * noise stay at level 0; a steady tone settles within a few steps and does not repeat a beat; a loud step
 * reaches full level in its first block; 120 BPM bass bursts give about two beats per second; the same
 * burst train with a +4000 or +20000 DC offset on every sample gives the same beats; a steady DC offset
 * with no signal gives no beats and no level; a steady bass tone does not repeat a beat; full-scale and
 * alternating full-scale input saturate at 255 without overflow; and a DC offset vanishes with the block
 * mean.
 *
 * Defect that makes it fail: a gate or gain that reports noise, a level that drifts or clips early, a
 * beat detector that misses bursts or retriggers on a steady tone, a low-pass that takes raw samples so
 * a DC offset hides the beat, an integer overflow on full-scale input, a DC offset that survives the mean
 * removal, or a beat counter that counts silence.
 *
 * Why no stronger test covers it: no other host suite builds pd_audio_dsp.c, and the DSP depends on a
 * live microphone that no host test can supply. The tests generate their own blocks from a documented
 * sine table and a deterministic noise generator, so the input is independent of the analyzer.
 *
 * The tests print one line per case and exit non-zero when a case fails, so run.sh stops on the first
 * failing run.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pd_audio_dsp.h"

/** Frames in one generated block. */
#define FRAMES PD_AUDIO_DSP_BLOCK_FRAMES

/** Count of failed checks. */
static int g_failures;

/** Records one failed check. */
static void check(int condition, const char *what, int line)
{
    if (!condition) {
        printf("FAIL line %d: %s\n", line, what);
        g_failures++;
    }
}

#define CHECK(cond) check((cond) != 0, #cond, __LINE__)

/** One period of a sine wave, 0 at index 0, scaled to the int16 range. */
static const int16_t SINE_TABLE[256] = {
         0,    804,   1608,   2410,   3212,   4011,   4808,   5602,
      6393,   7179,   7962,   8739,   9512,  10278,  11039,  11793,
     12539,  13279,  14010,  14732,  15446,  16151,  16846,  17530,
     18204,  18868,  19519,  20159,  20787,  21403,  22005,  22594,
     23170,  23731,  24279,  24811,  25329,  25832,  26319,  26790,
     27245,  27683,  28105,  28510,  28898,  29268,  29621,  29956,
     30273,  30571,  30852,  31113,  31356,  31580,  31785,  31971,
     32137,  32285,  32412,  32521,  32609,  32678,  32728,  32757,
     32767,  32757,  32728,  32678,  32609,  32521,  32412,  32285,
     32137,  31971,  31785,  31580,  31356,  31113,  30852,  30571,
     30273,  29956,  29621,  29268,  28898,  28510,  28105,  27683,
     27245,  26790,  26319,  25832,  25329,  24811,  24279,  23731,
     23170,  22594,  22005,  21403,  20787,  20159,  19519,  18868,
     18204,  17530,  16846,  16151,  15446,  14732,  14010,  13279,
     12539,  11793,  11039,  10278,   9512,   8739,   7962,   7179,
      6393,   5602,   4808,   4011,   3212,   2410,   1608,    804,
         0,   -804,  -1608,  -2410,  -3212,  -4011,  -4808,  -5602,
     -6393,  -7179,  -7962,  -8739,  -9512, -10278, -11039, -11793,
    -12539, -13279, -14010, -14732, -15446, -16151, -16846, -17530,
    -18204, -18868, -19519, -20159, -20787, -21403, -22005, -22594,
    -23170, -23731, -24279, -24811, -25329, -25832, -26319, -26790,
    -27245, -27683, -28105, -28510, -28898, -29268, -29621, -29956,
    -30273, -30571, -30852, -31113, -31356, -31580, -31785, -31971,
    -32137, -32285, -32412, -32521, -32609, -32678, -32728, -32757,
    -32767, -32757, -32728, -32678, -32609, -32521, -32412, -32285,
    -32137, -31971, -31785, -31580, -31356, -31113, -30852, -30571,
    -30273, -29956, -29621, -29268, -28898, -28510, -28105, -27683,
    -27245, -26790, -26319, -25832, -25329, -24811, -24279, -23731,
    -23170, -22594, -22005, -21403, -20787, -20159, -19519, -18868,
    -18204, -17530, -16846, -16151, -15446, -14732, -14010, -13279,
    -12539, -11793, -11039, -10278,  -9512,  -8739,  -7962,  -7179,
     -6393,  -5602,  -4808,  -4011,  -3212,  -2410,  -1608,   -804,
};

/** Returns the phase step for a tone at hz with the 16-bit phase accumulator. */
static uint32_t tone_step(uint32_t hz)
{
    return hz * 65536u / 16000u;
}

/** Fills one block with the same tone in both slots. */
static void fill_tone(int16_t *block, uint32_t *phase, uint32_t step, int32_t amplitude)
{
    for (size_t i = 0; i < FRAMES; i++) {
        /* Next sample of the tone. */
        int16_t value = (int16_t)((int32_t)SINE_TABLE[(*phase >> 8) & 0xFFu] * amplitude / 32767);

        block[i * 2] = value;
        block[i * 2 + 1] = value;
        *phase += step;
    }
}

/** Fills one block with uniform noise in both slots. */
static void fill_noise(int16_t *block, uint32_t *state, int32_t amplitude)
{
    for (size_t i = 0; i < FRAMES; i++) {
        *state = *state * 1664525u + 1013904223u;
        /* Noise sample in -amplitude..amplitude. */
        int32_t value = (int32_t)(*state >> 16) % (amplitude * 2 + 1) - amplitude;

        block[i * 2] = (int16_t)value;
        block[i * 2 + 1] = (int16_t)value;
    }
}

/** Adds a constant offset to every sample of both slots. */
static void add_dc(int16_t *block, int32_t offset)
{
    for (size_t i = 0; i < FRAMES * 2; i++) {
        /* Offset sample kept in the int16 range. */
        int32_t value = (int32_t)block[i] + offset;

        if (value > 32767) {
            value = 32767;
        } else if (value < -32768) {
            value = -32768;
        }
        block[i] = (int16_t)value;
    }
}

/** Fills one block with silence in both slots. */
static void fill_silence(int16_t *block)
{
    memset(block, 0, FRAMES * 2 * sizeof(int16_t));
}

/** Runs one block through the analysis and returns its level and beat counter. */
static void run_block(pd_audio_dsp_t *dsp, const int16_t *block, uint8_t *level, uint32_t *beats)
{
    pd_audio_dsp_result_t result;

    pd_audio_dsp_process(dsp, block, &result);
    *level = result.level;
    *beats = result.beat_seq;
}

/** Checks that silence never produces a level or a beat. */
static void test_silence(void)
{
    /* Interleaved stereo block under construction. */
    int16_t block[FRAMES * 2];
    /* Analysis state under test. */
    pd_audio_dsp_t dsp;

    pd_audio_dsp_init(&dsp);
    fill_silence(block);
    for (int i = 0; i < 128; i++) {
        /* Level and beat counter of block i. */
        uint8_t level;
        uint32_t beats;

        run_block(&dsp, block, &level, &beats);
        CHECK(level == 0);
        CHECK(beats == 0);
    }
    printf("silence: level 0, no beats\n");
}

/** Checks that low room noise stays below the gate after the floor settles. */
static void test_low_noise(void)
{
    /* Interleaved stereo block under construction. */
    int16_t block[FRAMES * 2];
    /* Analysis state under test. */
    pd_audio_dsp_t dsp;
    /* Noise generator state. */
    uint32_t random_state = 0x12345678u;
    /* Highest level after the first second. */
    uint8_t late_max = 0;
    /* Final beat counter. */
    uint32_t beats = 0;

    pd_audio_dsp_init(&dsp);
    for (int i = 0; i < 220; i++) {
        /* Level and beat counter of block i. */
        uint8_t level;

        fill_noise(block, &random_state, 40);
        run_block(&dsp, block, &level, &beats);
        if (i >= 100 && level > late_max) {
            late_max = level;
        }
    }
    CHECK(late_max == 0);
    printf("low noise: late max level %u, beats %u\n", late_max, (unsigned)beats);
}

/** Checks that a steady tone settles and stays at a high level. */
static void test_steady_tone(void)
{
    /* Interleaved stereo block under construction. */
    int16_t block[FRAMES * 2];
    /* Analysis state under test. */
    pd_audio_dsp_t dsp;
    /* Phase of the 1 kHz tone. */
    uint32_t phase = 0;
    /* Lowest level after the first second. */
    uint8_t late_min = 255;
    /* Highest level after the first second. */
    uint8_t late_max = 0;
    /* Final level and beat counter. */
    uint8_t level = 0;
    uint32_t beats = 0;

    pd_audio_dsp_init(&dsp);
    for (int i = 0; i < 320; i++) {
        fill_tone(block, &phase, tone_step(1000), 8000);
        run_block(&dsp, block, &level, &beats);
        if (i >= 100) {
            if (level < late_min) {
                late_min = level;
            }
            if (level > late_max) {
                late_max = level;
            }
        }
    }
    CHECK(late_min >= 200);
    CHECK(late_max - late_min <= 4);
    CHECK(beats <= 1);
    printf("steady tone: late level %u..%u, final %u, beats %u\n", late_min, late_max, level, (unsigned)beats);
}

/** Checks that a loud step reaches a high level in its first block. */
static void test_loud_step(void)
{
    /* Interleaved stereo block under construction. */
    int16_t block[FRAMES * 2];
    /* Analysis state under test. */
    pd_audio_dsp_t dsp;
    /* Noise generator state. */
    uint32_t random_state = 0xC0FFEEu;
    /* Phase of the loud tone. */
    uint32_t phase = 0;
    /* Level and beat counter values. */
    uint8_t level = 0;
    uint32_t beats = 0;

    pd_audio_dsp_init(&dsp);
    for (int i = 0; i < 200; i++) {
        fill_noise(block, &random_state, 40);
        run_block(&dsp, block, &level, &beats);
    }
    fill_tone(block, &phase, tone_step(1000), 20000);
    run_block(&dsp, block, &level, &beats);
    CHECK(level >= 250);
    printf("loud step: first-block level %u\n", level);
}

/** Checks that 120 BPM bass bursts produce about two beats per second. */
static void test_bass_bursts(void)
{
    /* Interleaved stereo block under construction. */
    int16_t block[FRAMES * 2];
    /* Analysis state under test. */
    pd_audio_dsp_t dsp;
    /* Phase of each 60 Hz burst. */
    uint32_t phase = 0;
    /* Total blocks: about 10 s of audio. */
    const int blocks = 620;
    /* Final level and beat counter. */
    uint8_t level = 0;
    uint32_t beats = 0;

    pd_audio_dsp_init(&dsp);
    for (int i = 0; i < blocks; i++) {
        if (i % 31 < 6) {
            fill_tone(block, &phase, tone_step(60), 12000);
        } else {
            fill_silence(block);
            phase = 0;
        }
        run_block(&dsp, block, &level, &beats);
    }
    CHECK(beats >= 17 && beats <= 21);
    printf("120 BPM bass: %u beats in %.2f s (%.2f/s)\n", (unsigned)beats,
           (double)blocks * FRAMES / 16000.0, (double)beats * 16000.0 / (blocks * FRAMES));
}

/** Runs the 120 BPM bass burst train with a constant DC offset and returns the beat count. */
static uint32_t run_bursts_with_dc(int32_t dc)
{
    /* Interleaved stereo block under construction. */
    int16_t block[FRAMES * 2];
    /* Analysis state under test. */
    pd_audio_dsp_t dsp;
    /* Phase of each 60 Hz burst. */
    uint32_t phase = 0;
    /* Total blocks: about 10 s of audio. */
    const int blocks = 620;
    /* Final level and beat counter. */
    uint8_t level = 0;
    uint32_t beats = 0;

    pd_audio_dsp_init(&dsp);
    for (int i = 0; i < blocks; i++) {
        if (i % 31 < 6) {
            fill_tone(block, &phase, tone_step(60), 12000);
        } else {
            fill_silence(block);
            phase = 0;
        }
        add_dc(block, dc);
        run_block(&dsp, block, &level, &beats);
    }
    return beats;
}

/**
 * Checks that a DC offset on the same 120 BPM bass burst train does not hide the beat.
 * Raw samples feed the low-pass in the old code, so the DC energy dwarfs the bursts.
 */
static void test_bass_bursts_dc_offset(void)
{
    /* Beats with the offset the hardware can show. */
    uint32_t beats_small = run_bursts_with_dc(4000);
    /* Beats with an offset large enough to swamp the raw-sample energy of the old low-pass. */
    uint32_t beats_large = run_bursts_with_dc(20000);

    CHECK(beats_small >= 17 && beats_small <= 21);
    CHECK(beats_large >= 17 && beats_large <= 21);
    printf("120 BPM bass with DC: 4000 -> %u beats, 20000 -> %u beats\n", (unsigned)beats_small,
           (unsigned)beats_large);
}

/** Checks that a steady DC offset with no signal produces no beats. */
static void test_dc_only_no_beats(void)
{
    /* Interleaved stereo block under construction. */
    int16_t block[FRAMES * 2];
    /* Analysis state under test. */
    pd_audio_dsp_t dsp;
    /* Constant DC offset on every sample. */
    const int32_t dc = 20000;
    /* Final level and beat counter. */
    uint8_t level = 0;
    uint32_t beats = 0;

    pd_audio_dsp_init(&dsp);
    fill_silence(block);
    add_dc(block, dc);
    for (int i = 0; i < 620; i++) {
        run_block(&dsp, block, &level, &beats);
    }
    CHECK(level == 0);
    CHECK(beats == 0);
    printf("steady %d DC: level %u, beats %u\n", (int)dc, level, (unsigned)beats);
}

/** Checks that a steady bass tone does not produce repeated beats. */
static void test_steady_no_beats(void)
{
    /* Interleaved stereo block under construction. */
    int16_t block[FRAMES * 2];
    /* Analysis state under test. */
    pd_audio_dsp_t dsp;
    /* Phase of the 100 Hz tone. */
    uint32_t phase = 0;
    /* Beat counter after one second. */
    uint32_t beats_after_one_s = 0;
    /* Final level and beat counter. */
    uint8_t level = 0;
    uint32_t beats = 0;

    pd_audio_dsp_init(&dsp);
    for (int i = 0; i < 320; i++) {
        fill_tone(block, &phase, tone_step(100), 10000);
        run_block(&dsp, block, &level, &beats);
        if (i == 63) {
            beats_after_one_s = beats;
        }
    }
    CHECK(beats == beats_after_one_s);
    printf("steady bass tone: beats after 1 s %u, final %u (no repeats)\n", (unsigned)beats_after_one_s,
           (unsigned)beats);
}

/** Checks that full-scale clipped input does not overflow the analysis. */
static void test_full_scale(void)
{
    /* Interleaved stereo block under construction. */
    int16_t block[FRAMES * 2];
    /* Analysis state under test. */
    pd_audio_dsp_t dsp;
    /* Phase of the full-scale tone. */
    uint32_t phase = 0;
    /* Final level and beat counter. */
    uint8_t level = 0;
    uint32_t beats = 0;

    pd_audio_dsp_init(&dsp);
    for (int i = 0; i < 400; i++) {
        fill_tone(block, &phase, tone_step(1000), 32767);
        run_block(&dsp, block, &level, &beats);
        if (i >= 100) {
            CHECK(level == 255);
        }
    }
    CHECK(level == 255);
    printf("full scale: level %u, beats %u\n", level, (unsigned)beats);

    /* Alternating positive maximum and negative minimum exercise both square extremes. */
    pd_audio_dsp_init(&dsp);
    for (int i = 0; i < 200; i++) {
        for (size_t j = 0; j < FRAMES; j++) {
            /* Alternating full-scale sample. */
            int16_t value = j < FRAMES / 2 ? 32767 : -32768;

            block[j * 2] = value;
            block[j * 2 + 1] = value;
        }
        run_block(&dsp, block, &level, &beats);
        if (i >= 100) {
            CHECK(level == 255);
        }
    }
    printf("full-scale square: level %u, beats %u\n", level, (unsigned)beats);

    /* A constant full-scale offset must vanish with the block mean, not overflow. */
    pd_audio_dsp_init(&dsp);
    for (size_t i = 0; i < FRAMES; i++) {
        block[i * 2] = 32767;
        block[i * 2 + 1] = 32767;
    }
    run_block(&dsp, block, &level, &beats);
    CHECK(level == 0);
    printf("full-scale DC: level %u\n", level);
}

int main(void)
{
    test_silence();
    test_low_noise();
    test_steady_tone();
    test_loud_step();
    test_bass_bursts();
    test_bass_bursts_dc_offset();
    test_dc_only_no_beats();
    test_steady_no_beats();
    test_full_scale();
    if (g_failures != 0) {
        printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("all audio DSP checks passed\n");
    return 0;
}
