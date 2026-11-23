/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Audio input bring-up for the ES8311 codec and the built-in microphone.
 * Owner: audio. Contract: pd.h "Audio input".
 *
 * The module finds the codec on I2C and reads its chip ID once at boot. It opens capture with the
 * power on while the render task reports that the light shows music, analyzes each stereo block,
 * and keeps per-channel level statistics for GET /api/audio. A failed bring-up is
 * logged and stays in the failed stage. The pins come from the product descriptor
 * (pd_audio_hw_t); the Status values are the decoded stock values from
 * docs/hardware-status.md and are not yet measured.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>

#include "cJSON.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "es8311_codec.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "pd.h"
#include "pd_audio_dsp.h"

/* This file links only into builds with PD_HAS_AUDIO (light family with PD_AUDIO ON). */
#ifndef PD_HAS_AUDIO
#error "pd_audio.c needs PD_HAS_AUDIO"
#endif

/** Log tag of this module. */
static const char *TAG = "ps_audio";

/** Capture sample rate in Hz. */
#define AUDIO_RATE_HZ 16000
/** Stereo frames in one read block: 16 ms at 16 kHz. It is the DSP block size. */
#define AUDIO_BLOCK_FRAMES PD_AUDIO_DSP_BLOCK_FRAMES
/** Microphone gain at start, in dB. */
#define AUDIO_GAIN_DB_DEFAULT 24
/** ES8311 microphone gain register. Bits 0..2 hold the gain step. */
#define AUDIO_REG_MIC_GAIN 0x16
/** Absolute sample value that counts as clipped. */
#define AUDIO_CLIP_LEVEL 32700
/** Longest wait while capture is off or recovering, so mode and OTA changes are seen within 200 ms. */
#define AUDIO_IDLE_POLL_MS 100
/** Delay before a new capture open attempt after a failure. */
#define AUDIO_RETRY_MS 5000
/** Blocks skipped after a reset, so start-up transients and buffered old-gain blocks do not count. */
#define AUDIO_SKIP_BLOCKS 8
/** Most I2C addresses kept from the bus scan. */
#define AUDIO_FOUND_MAX 8

/** Level statistics of one I2S channel. Values are raw 16-bit sample units. */
typedef struct {
    int32_t dc;        /**< Mean of the last block. */
    uint32_t rms;      /**< RMS of the last block after DC removal. */
    uint32_t rms_min;  /**< Lowest block RMS since the reset: the noise floor estimate. */
    uint32_t rms_max;  /**< Highest block RMS since the reset. */
    uint32_t peak;     /**< Largest absolute sample of the last block. */
    uint32_t peak_max; /**< Largest absolute sample since the reset. */
    uint32_t clips;    /**< Samples at or above AUDIO_CLIP_LEVEL since the reset. */
} audio_chan_t;

/** Diagnostic state shared between the audio task and the web handler. */
typedef struct {
    const char *stage;              /**< Bring-up stage: starting, i2c, i2s, codec, idle, running, or failed. */
    char error[80];                 /**< Reason for the failed stage, empty otherwise. */
    uint8_t found[AUDIO_FOUND_MAX]; /**< 7-bit addresses that answered the I2C scan. */
    uint8_t found_count;            /**< Number of valid entries in found. */
    int chip_id;                    /**< Chip ID from registers 0xFD and 0xFE, or -1. */
    int chip_ver;                   /**< Chip version from register 0xFF, or -1. */
    int gain_db;                    /**< Gain read back from the codec register, or -1 when unknown. */
    uint32_t blocks;                /**< Blocks measured since the reset. */
    uint32_t skip;                  /**< Blocks still to skip after the reset. */
    int64_t first_us;               /**< esp_timer time of the first measured block since the reset. */
    int64_t last_us;                /**< esp_timer time of the last measured block. */
    uint32_t read_errors;           /**< Failed block reads since start. */
    uint32_t proc_us_last;          /**< Statistics time of the last block in microseconds. */
    uint32_t proc_us_max;           /**< Longest statistics time since the reset. */
    audio_chan_t ch[2];             /**< Left and right channel statistics. */
} audio_diag_t;

/** Diagnostic state. Guarded by s_lock. */
static audio_diag_t s_diag = {.stage = "starting", .chip_id = -1, .chip_ver = -1, .gain_db = -1};
/** Lock for s_diag and the pending gain. NULL until pd_audio_start creates it; readers use defaults while it is NULL. */
static SemaphoreHandle_t s_lock;
/** Gain requested by the web handler, -1 when none. Guarded by s_lock. */
static int s_gain_req = -1;
/** Audio task handle, for the stack report. */
static TaskHandle_t s_task;
/** One interleaved stereo block of 16-bit samples. Used only by the audio task. */
static int16_t s_block[AUDIO_BLOCK_FRAMES * 2];
/**
 * Sound features in one atomic word: bit 0 is live, bits 1..8 hold the level, bits 9..31 hold
 * beat_seq & 0x7FFFFF. One load reads a consistent snapshot. pd_fx_music compares beat_seq
 * only for inequality, so the 23-bit wrap is safe.
 */
static _Atomic uint32_t s_level;
/** True while the light shows music. Set by the render task through pd_audio_want(). */
static _Atomic bool s_want;

/** Sets whether the light shows music now. Capture runs only while it is true. */
void pd_audio_want(bool on)
{
    atomic_store(&s_want, on);
}

/** Takes the diagnostic lock. Returns false when audio never started, so readers use defaults. */
static bool diag_take(void)
{
    if (s_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    return true;
}

/** Publishes sound features to the render task without a lock or a wait. */
static void publish_level(bool live, uint8_t level, uint32_t beat_seq)
{
    atomic_store(&s_level, (live ? 1u : 0u) | ((uint32_t)level << 1) | ((beat_seq & 0x7FFFFFu) << 9));
}

/** Marks the published sound features stale and clears the level. */
static void publish_stopped(void)
{
    atomic_store(&s_level, 0);
}

/** Marks the bring-up as failed with a reason, and logs it in the event log. */
static void fail(const char *fmt, const char *detail)
{
    /* Formatted reason. */
    char msg[sizeof(s_diag.error)];

    snprintf(msg, sizeof(msg), fmt, detail);
    if (diag_take()) {
        s_diag.stage = "failed";
        snprintf(s_diag.error, sizeof(s_diag.error), "%s", msg);
        xSemaphoreGive(s_lock);
    }
    pd_log_event(PD_LOG_WARN, "Audio: %s", msg);
}

/** Sets the bring-up stage shown by GET /api/audio. */
static void set_stage(const char *stage)
{
    if (diag_take()) {
        s_diag.stage = stage;
        if (strcmp(stage, "failed") != 0) {
            s_diag.error[0] = '\0';
        }
        xSemaphoreGive(s_lock);
    }
}

/** Sets the idle stage: the codec is ready and capture is off. */
static void set_idle(void)
{
    if (diag_take()) {
        s_diag.stage = "idle";
        s_diag.error[0] = '\0';
        xSemaphoreGive(s_lock);
    }
}

/** Records a capture start failure without stopping the task, so a later retry can work. */
static void capture_failed(const char *what, esp_err_t err)
{
    /* Formatted reason. */
    char msg[sizeof(s_diag.error)];

    snprintf(msg, sizeof(msg), "%s (code %d)", what, (int)err);
    if (diag_take()) {
        s_diag.stage = "failed";
        snprintf(s_diag.error, sizeof(s_diag.error), "%s", msg);
        xSemaphoreGive(s_lock);
    }
    pd_log_event(PD_LOG_WARN, "Audio: %s", msg);
}

/** Closes capture, clears a queued gain change, and returns to the idle stage. */
static void stop_capture(esp_codec_dev_handle_t dev)
{
    esp_codec_dev_close(dev);
    set_idle();
    publish_stopped();
    if (diag_take()) {
        s_gain_req = -1;
        xSemaphoreGive(s_lock);
    }
}

/** Returns the gain to apply on a new capture: the last read-back, or the default. */
static int capture_gain(void)
{
    /* Gain of the last capture, or the default before the first open. */
    int gain;

    if (!diag_take()) {
        return AUDIO_GAIN_DB_DEFAULT;
    }
    gain = s_diag.gain_db >= 0 ? s_diag.gain_db : AUDIO_GAIN_DB_DEFAULT;
    xSemaphoreGive(s_lock);
    return gain;
}

/** Clears the statistics window. Call with s_lock held. */
static void reset_stats_locked(void)
{
    s_diag.blocks = 0;
    s_diag.skip = AUDIO_SKIP_BLOCKS;
    s_diag.proc_us_max = 0;
    memset(s_diag.ch, 0, sizeof(s_diag.ch));
    s_diag.ch[0].rms_min = UINT32_MAX;
    s_diag.ch[1].rms_min = UINT32_MAX;
}

/** Scans the I2C bus and reads the ES8311 chip ID. Returns the 7-bit codec address, or -1. */
static int probe_codec(i2c_master_bus_handle_t bus)
{
    /* Address that answered and matches an ES8311 address, or -1. */
    int codec = -1;
    /* Device handle for the ID read, NULL until it is added. */
    i2c_master_dev_handle_t dev = NULL;
    /* Device settings for the ID read. */
    i2c_device_config_t dev_cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .scl_speed_hz = 100000};
    /* ID register numbers: ID1, ID2, version. */
    static const uint8_t k_id_regs[3] = {0xFD, 0xFE, 0xFF};
    /* Values read from the ID registers. */
    uint8_t id[3] = {0};
    /* Result of the register reads. */
    esp_err_t err;

    for (uint8_t addr = 0x08; addr < 0x78; addr++) {
        if (i2c_master_probe(bus, addr, 20) != ESP_OK) {
            continue;
        }
        if (diag_take()) {
            if (s_diag.found_count < AUDIO_FOUND_MAX) {
                s_diag.found[s_diag.found_count++] = addr;
            }
            xSemaphoreGive(s_lock);
        }
        /* The ES8311 answers at 0x18 with CE low or 0x19 with CE high. */
        if (codec < 0 && (addr == 0x18 || addr == 0x19)) {
            codec = addr;
        }
    }
    if (codec < 0) {
        return -1;
    }
    dev_cfg.device_address = (uint16_t)codec;
    err = i2c_master_bus_add_device(bus, &dev_cfg, &dev);
    for (size_t i = 0; i < 3 && err == ESP_OK; i++) {
        err = i2c_master_transmit_receive(dev, &k_id_regs[i], 1, &id[i], 1, 50);
    }
    if (err == ESP_OK) {
        if (diag_take()) {
            s_diag.chip_id = (id[0] << 8) | id[1];
            s_diag.chip_ver = id[2];
            xSemaphoreGive(s_lock);
        }
        pd_log_event(PD_LOG_INFO, "Audio: codec at 0x%02x, chip ID 0x%02x%02x, version 0x%02x", codec, id[0], id[1], id[2]);
    } else {
        pd_log_event(PD_LOG_WARN, "Audio: codec at 0x%02x, chip ID read failed: %s", codec, esp_err_to_name(err));
    }
    if (dev != NULL) {
        i2c_master_bus_rm_device(dev);
    }
    return codec;
}

/** Updates the statistics with one stereo block of AUDIO_BLOCK_FRAMES frames. */
static void measure_block(const int16_t *block)
{
    /* Start of the statistics time measurement. */
    int64_t t0 = esp_timer_get_time();
    /* Sample sums per channel. */
    int64_t sum[2] = {0, 0};
    /* Sums of squares per channel. */
    uint64_t sq[2] = {0, 0};
    /* Largest absolute sample per channel in this block. */
    uint32_t peak[2] = {0, 0};
    /* Clipped samples per channel in this block. */
    uint32_t clips[2] = {0, 0};
    /* Block mean per channel. */
    int32_t dc[2];
    /* Block RMS per channel after DC removal. */
    uint32_t rms[2];
    /* Statistics time of this block in microseconds. */
    uint32_t proc_us;

    for (size_t i = 0; i < AUDIO_BLOCK_FRAMES; i++) {
        for (size_t c = 0; c < 2; c++) {
            /* One sample of channel c. */
            int32_t x = block[i * 2 + c];
            /* Absolute value of the sample. */
            uint32_t a = (uint32_t)(x < 0 ? -x : x);

            sum[c] += x;
            sq[c] += (uint64_t)((int64_t)x * x);
            if (a > peak[c]) {
                peak[c] = a;
            }
            if (a >= AUDIO_CLIP_LEVEL) {
                clips[c]++;
            }
        }
    }
    for (size_t c = 0; c < 2; c++) {
        dc[c] = (int32_t)(sum[c] / AUDIO_BLOCK_FRAMES);
        /* Variance after DC removal in integer sample units, floored at zero when rounding goes negative. */
        int64_t ivar = (int64_t)sq[c] - sum[c] * sum[c] / (int64_t)AUDIO_BLOCK_FRAMES;

        ivar /= (int64_t)AUDIO_BLOCK_FRAMES;
        rms[c] = pd_audio_dsp_isqrt((uint64_t)(ivar > 0 ? ivar : 0));
    }
    proc_us = (uint32_t)(esp_timer_get_time() - t0);

    if (diag_take()) {
        s_diag.proc_us_last = proc_us;
        if (s_diag.skip > 0) {
            s_diag.skip--;
        } else {
            if (s_diag.blocks == 0) {
                s_diag.first_us = t0;
            }
            s_diag.last_us = t0;
            s_diag.blocks++;
            if (proc_us > s_diag.proc_us_max) {
                s_diag.proc_us_max = proc_us;
            }
            for (size_t c = 0; c < 2; c++) {
                /* Statistics of channel c. */
                audio_chan_t *ch = &s_diag.ch[c];

                ch->dc = dc[c];
                ch->rms = rms[c];
                ch->peak = peak[c];
                ch->clips += clips[c];
                if (rms[c] < ch->rms_min) {
                    ch->rms_min = rms[c];
                }
                if (rms[c] > ch->rms_max) {
                    ch->rms_max = rms[c];
                }
                if (peak[c] > ch->peak_max) {
                    ch->peak_max = peak[c];
                }
            }
        }
        xSemaphoreGive(s_lock);
    }
}

/** Sets the microphone gain, reads it back from the codec, and starts a new statistics window. */
static void apply_gain(esp_codec_dev_handle_t dev, int gain_db)
{
    /* Gain register value read back from the codec. */
    int reg = 0;
    /* Applied gain in dB, -1 when the read-back failed. */
    int applied = -1;

    /* esp_codec_dev 1.6.2 ignores the register write result, so only the read-back proves the gain. */
    esp_codec_dev_set_in_gain(dev, (float)gain_db);
    if (esp_codec_dev_read_reg(dev, AUDIO_REG_MIC_GAIN, &reg) == ESP_CODEC_DEV_OK) {
        applied = (reg & 0x07) * 6;
    }
    if (applied != gain_db) {
        ESP_LOGW(TAG, "gain %d dB requested, codec reports %d dB", gain_db, applied);
    }
    if (diag_take()) {
        s_diag.gain_db = applied;
        reset_stats_locked();
        xSemaphoreGive(s_lock);
    }
}

/**
 * Releases bring-up resources in reverse creation order. Each handle is released only when
 * non-NULL, so every failure path can call it with the handles created so far.
 */
static void bringup_release(void *codec_if, void *data_if, void *ctrl_if, i2s_chan_handle_t rx,
                            i2c_master_bus_handle_t bus)
{
    if (codec_if != NULL) {
        audio_codec_delete_codec_if(codec_if);
    }
    if (data_if != NULL) {
        audio_codec_delete_data_if(data_if);
    }
    if (ctrl_if != NULL) {
        audio_codec_delete_ctrl_if(ctrl_if);
    }
    if (rx != NULL) {
        i2s_del_channel(rx);
    }
    if (bus != NULL) {
        i2c_del_master_bus(bus);
    }
}

/** Audio task: brings up the codec, then reads and measures blocks forever. */
static void audio_task(void *arg)
{
    /* Microphone codec pins from the product descriptor. */
    const pd_audio_hw_t *hw = pd_product()->audio;
    /* I2C bus settings for the codec. */
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = hw != NULL ? hw->i2c_sda : -1,
        .scl_io_num = hw != NULL ? hw->i2c_scl : -1,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    /* I2C bus handle. */
    i2c_master_bus_handle_t bus = NULL;
    /* 7-bit codec address. */
    int addr;
    /* I2S receive channel settings: master, no transmit channel. */
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    /* I2S standard-mode settings. esp_codec_dev reconfigures clock and slots on open. */
    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = hw != NULL ? hw->i2s_mclk : -1,
            .bclk = hw != NULL ? hw->i2s_bclk : -1,
            .ws = hw != NULL ? hw->i2s_ws : -1,
            .dout = I2S_GPIO_UNUSED,
            .din = hw != NULL ? hw->i2s_din : -1,
        },
    };
    /* I2S receive channel. */
    i2s_chan_handle_t rx = NULL;
    /* Codec control interface settings. esp_codec_dev takes 8-bit addresses. */
    audio_codec_i2c_cfg_t i2c_cfg = {.port = I2C_NUM_0};
    /* Codec data interface settings. */
    audio_codec_i2s_cfg_t i2s_cfg = {.port = I2S_NUM_0};
    /* ES8311 settings: ADC only, I2S slave, MCLK from the codec MCLK pin, no PA pin. */
    es8311_codec_cfg_t es_cfg = {
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_ADC,
        .pa_pin = -1,
        .use_mclk = true,
        .no_dac_ref = true,
    };
    /* Codec device settings. */
    esp_codec_dev_cfg_t dev_cfg = {.dev_type = ESP_CODEC_DEV_TYPE_IN};
    /* Capture format: 16-bit stereo, so both slots can be checked for the microphone. */
    esp_codec_dev_sample_info_t fs = {.bits_per_sample = 16, .channel = 2, .sample_rate = AUDIO_RATE_HZ};
    /* Codec device handle. */
    esp_codec_dev_handle_t dev = NULL;
    /* Interface handles owned by the task, NULL until created. */
    void *ctrl_if = NULL;
    void *data_if = NULL;
    void *codec_if = NULL;
    /* Result of the setup calls. */
    esp_err_t err;
    /* Gain waiting to be applied, -1 when none. */
    int gain;
    /* Analysis state of one capture session. */
    pd_audio_dsp_t dsp;
    /* True while the codec is open and blocks are read. */
    bool capturing = false;
    /* esp_timer time of the next allowed open attempt, 0 when none. */
    int64_t retry_us = 0;
    /* Sound features of one block. */
    pd_audio_dsp_result_t result;

    (void)arg;
    if (hw == NULL) {
        fail("%s", "no audio pins in the product descriptor");
        vTaskDelete(NULL);
        return;
    }
    set_stage("i2c");
    err = i2c_new_master_bus(&bus_cfg, &bus);
    if (err != ESP_OK) {
        /* Formatted reason with the descriptor pins. */
        char detail[64];

        snprintf(detail, sizeof(detail), "I2C bus on GPIO%d/%d failed: %s", hw->i2c_sda, hw->i2c_scl,
                 esp_err_to_name(err));
        fail("%s", detail);
        vTaskDelete(NULL);
        return;
    }
    addr = probe_codec(bus);
    if (addr < 0) {
        /* Formatted reason with the descriptor pins. */
        char detail[64];

        snprintf(detail, sizeof(detail), "no ES8311 answered at 0x18 or 0x19 on GPIO%d/%d", hw->i2c_sda,
                 hw->i2c_scl);
        fail("%s", detail);
        bringup_release(NULL, NULL, NULL, NULL, bus);
        vTaskDelete(NULL);
        return;
    }

    set_stage("i2s");
    err = i2s_new_channel(&chan_cfg, NULL, &rx);
    if (err == ESP_OK) {
        err = i2s_channel_init_std_mode(rx, &std_cfg);
    }
    if (err != ESP_OK) {
        fail("I2S receive channel failed: %s", esp_err_to_name(err));
        bringup_release(NULL, NULL, NULL, rx, bus);
        vTaskDelete(NULL);
        return;
    }

    set_stage("codec");
    i2c_cfg.addr = (uint8_t)(addr << 1);
    i2c_cfg.bus_handle = bus;
    i2s_cfg.rx_handle = rx;
    ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    es_cfg.ctrl_if = ctrl_if;
    data_if = audio_codec_new_i2s_data(&i2s_cfg);
    dev_cfg.data_if = data_if;
    codec_if = ctrl_if != NULL ? es8311_codec_new(&es_cfg) : NULL;
    dev_cfg.codec_if = codec_if;
    if (codec_if != NULL && data_if != NULL) {
        dev = esp_codec_dev_new(&dev_cfg);
    }
    if (dev == NULL) {
        fail("%s", "ES8311 device setup failed");
        bringup_release(codec_if, data_if, ctrl_if, rx, bus);
        vTaskDelete(NULL);
        return;
    }
    pd_audio_dsp_init(&dsp);
    set_idle();
    publish_stopped();
    pd_log_event(PD_LOG_INFO, "Audio: codec ready, capture off");

    for (;;) {
        /* True while the light shows music. The render task sets it every frame; the OTA plan is
         * not music, so OTA stops capture. */
        bool want;

        want = atomic_load(&s_want);

        if (capturing && !want) {
            stop_capture(dev);
            capturing = false;
            pd_log_event(PD_LOG_INFO, "Audio: capture stopped");
            continue;
        }
        if (!capturing && want) {
            /* Result of the open call. */
            esp_err_t open_err;

            if (retry_us != 0 && esp_timer_get_time() < retry_us) {
                vTaskDelay(pdMS_TO_TICKS(AUDIO_IDLE_POLL_MS));
                continue;
            }
            open_err = (esp_err_t)esp_codec_dev_open(dev, &fs);
            if (open_err != ESP_CODEC_DEV_OK) {
                /* A partial open leaves the device flagged open, so close before a retry. */
                esp_codec_dev_close(dev);
                capture_failed("capture open failed", open_err);
                publish_stopped();
                retry_us = esp_timer_get_time() + (int64_t)AUDIO_RETRY_MS * 1000;
                vTaskDelay(pdMS_TO_TICKS(AUDIO_IDLE_POLL_MS));
                continue;
            }
            apply_gain(dev, capture_gain());
            pd_audio_dsp_reset(&dsp);
            set_stage("running");
            capturing = true;
            retry_us = 0;
            pd_log_event(PD_LOG_INFO, "Audio: capture running at %d Hz", AUDIO_RATE_HZ);
        }
        if (!capturing) {
            if (!want) {
                set_idle();
            }
            vTaskDelay(pdMS_TO_TICKS(AUDIO_IDLE_POLL_MS));
            continue;
        }

        gain = -1;
        if (diag_take()) {
            gain = s_gain_req;
            s_gain_req = -1;
            xSemaphoreGive(s_lock);
        }
        if (gain >= 0) {
            apply_gain(dev, gain);
        }
        if (esp_codec_dev_read(dev, s_block, sizeof(s_block)) != ESP_CODEC_DEV_OK) {
            if (diag_take()) {
                s_diag.read_errors++;
                xSemaphoreGive(s_lock);
            }
            publish_stopped();
            vTaskDelay(pdMS_TO_TICKS(AUDIO_IDLE_POLL_MS));
            continue;
        }
        measure_block(s_block);
        pd_audio_dsp_process(&dsp, s_block, &result);
        publish_level(true, result.level, result.beat_seq);
    }
}

esp_err_t pd_audio_start(void)
{
    if (pd_product()->audio == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
        if (s_lock == NULL) {
            fail("%s", "audio lock could not be created");
            return ESP_ERR_NO_MEM;
        }
    }
    if (xTaskCreate(audio_task, "ps_audio", 6144, NULL, 3, &s_task) != pdPASS) {
        s_task = NULL;
        fail("%s", "audio task could not be created");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t pd_audio_reset(int gain_db)
{
    /* True when capture runs and accepts requests. */
    bool running;

    if (gain_db != -1 && (gain_db < 0 || gain_db > 42 || gain_db % 6 != 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!diag_take()) {
        return ESP_ERR_INVALID_STATE;
    }
    running = strcmp(s_diag.stage, "running") == 0;
    if (running) {
        reset_stats_locked();
        if (gain_db >= 0) {
            s_gain_req = gain_db;
        }
    }
    xSemaphoreGive(s_lock);
    return running ? ESP_OK : ESP_ERR_INVALID_STATE;
}

/** Returns the microphone status for the state document. */
const char *pd_audio_state(void)
{
    /* Stage copied under the lock. */
    const char *stage;

    if (!diag_take()) {
        return "off";
    }
    stage = s_diag.stage;
    xSemaphoreGive(s_lock);
    if (strcmp(stage, "running") == 0) {
        return "running";
    }
    if (strcmp(stage, "failed") == 0) {
        return "failed";
    }
    return "off";
}

/** Copies the latest sound features without a lock or a wait. */
void pd_audio_level(pd_audio_level_t *out)
{
    /* Level word read once, so the live flag, the level, and the beat sequence belong together. */
    uint32_t word;

    if (out == NULL) {
        return;
    }
    word = atomic_load(&s_level);
    out->live = (word & 1u) != 0;
    out->level = (uint8_t)((word >> 1) & 0xFFu);
    out->beat_seq = (word >> 9) & 0x7FFFFFu;
}

/** Converts a raw RMS or peak value to dB relative to full scale, rounded to 0.1 dB and floored at -96 dB. */
static double to_dbfs(uint32_t value)
{
    return value == 0 ? -96.0 : round(fmax(-96.0, 20.0 * log10((double)value / 32768.0)) * 10.0) / 10.0;
}

char *pd_audio_diag_json(void)
{
    /* Copy of the diagnostic state taken under the lock, or the start stage before the task runs. */
    audio_diag_t d = {.stage = "starting", .chip_id = -1, .chip_ver = -1, .gain_db = -1};
    /* Latest sound features published by the audio task. */
    pd_audio_level_t level;
    /* Root of the diagnostic document. */
    cJSON *root = cJSON_CreateObject();
    /* Array or channel object under construction. */
    cJSON *node;
    /* Seconds between the first and the last measured block. */
    double span_s;
    /* Hex text of addresses and IDs. */
    char hex[12];
    /* Serialized document. */
    char *json;

    if (root == NULL) {
        return NULL;
    }
    if (diag_take()) {
        d = s_diag;
        xSemaphoreGive(s_lock);
    }
    pd_audio_level(&level);

    cJSON_AddStringToObject(root, "stage", d.stage);
    cJSON_AddStringToObject(root, "error", d.error);
    node = cJSON_AddArrayToObject(root, "i2c_found");
    for (uint8_t i = 0; node != NULL && i < d.found_count; i++) {
        snprintf(hex, sizeof(hex), "0x%02x", d.found[i]);
        cJSON_AddItemToArray(node, cJSON_CreateString(hex));
    }
    if (d.chip_id >= 0) {
        snprintf(hex, sizeof(hex), "0x%04x", (unsigned)d.chip_id);
        cJSON_AddStringToObject(root, "chip_id", hex);
        cJSON_AddNumberToObject(root, "chip_ver", d.chip_ver);
    } else {
        cJSON_AddNullToObject(root, "chip_id");
        cJSON_AddNullToObject(root, "chip_ver");
    }
    if (d.gain_db >= 0) {
        cJSON_AddNumberToObject(root, "gain_db", d.gain_db);
    } else {
        cJSON_AddNullToObject(root, "gain_db");
    }
    cJSON_AddNumberToObject(root, "level", level.level);
    cJSON_AddNumberToObject(root, "beat_seq", level.beat_seq);
    cJSON_AddNumberToObject(root, "rate_hz", AUDIO_RATE_HZ);
    /* Blocks start AUDIO_BLOCK_FRAMES frames apart, so blocks - 1 intervals span first to last. */
    span_s = d.blocks > 1 ? (double)(d.last_us - d.first_us) / 1e6 : 0.0;
    cJSON_AddNumberToObject(root, "window_s", round(span_s * 10.0) / 10.0);
    cJSON_AddNumberToObject(root, "rate_measured_hz",
                            span_s > 0.0 ? round((double)(d.blocks - 1) * AUDIO_BLOCK_FRAMES / span_s) : 0.0);
    cJSON_AddNumberToObject(root, "blocks", d.blocks);
    cJSON_AddNumberToObject(root, "read_errors", d.read_errors);
    cJSON_AddNumberToObject(root, "proc_us_last", d.proc_us_last);
    cJSON_AddNumberToObject(root, "proc_us_max", d.proc_us_max);
    cJSON_AddNumberToObject(root, "block_us", (double)AUDIO_BLOCK_FRAMES * 1e6 / AUDIO_RATE_HZ);
    node = cJSON_AddArrayToObject(root, "channels");
    for (size_t c = 0; node != NULL && c < 2; c++) {
        /* Statistics of channel c. */
        const audio_chan_t *ch = &d.ch[c];
        /* JSON object of channel c. */
        cJSON *obj = cJSON_CreateObject();
        /* Noise floor, 0 before the first measured block. */
        uint32_t rms_min = ch->rms_min == UINT32_MAX ? 0 : ch->rms_min;

        if (obj == NULL) {
            break;
        }
        cJSON_AddStringToObject(obj, "slot", c == 0 ? "left" : "right");
        cJSON_AddNumberToObject(obj, "dc", ch->dc);
        cJSON_AddNumberToObject(obj, "rms", ch->rms);
        cJSON_AddNumberToObject(obj, "rms_dbfs", to_dbfs(ch->rms));
        cJSON_AddNumberToObject(obj, "rms_min", rms_min);
        cJSON_AddNumberToObject(obj, "rms_min_dbfs", to_dbfs(rms_min));
        cJSON_AddNumberToObject(obj, "rms_max", ch->rms_max);
        cJSON_AddNumberToObject(obj, "rms_max_dbfs", to_dbfs(ch->rms_max));
        cJSON_AddNumberToObject(obj, "peak", ch->peak);
        cJSON_AddNumberToObject(obj, "peak_max", ch->peak_max);
        cJSON_AddNumberToObject(obj, "clips", ch->clips);
        cJSON_AddItemToArray(node, obj);
    }
    cJSON_AddNumberToObject(root, "heap_free", (double)heap_caps_get_free_size(MALLOC_CAP_DEFAULT));
    cJSON_AddNumberToObject(root, "heap_min", (double)heap_caps_get_minimum_free_size(MALLOC_CAP_DEFAULT));
    /* A failed bring-up deletes the task, so its stack is reported only while it runs. */
    if (strcmp(d.stage, "running") == 0) {
        cJSON_AddNumberToObject(root, "stack_free", (double)uxTaskGetStackHighWaterMark(s_task));
    } else {
        cJSON_AddNullToObject(root, "stack_free");
    }
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}
