/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * LED strip driver, render task, and the light state machine.
 *
 * See pd.h for the contract and docs/DESIGN.md section 7 for the behavior. The frame policy lives
 * in pd_light_logic.c: this shell owns the strip drivers, the render task, the published frames,
 * and the output pipeline, and calls pd_light_step() once per frame. Only the render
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
#include "pd_light_logic.h"

/** Log tag for this module. */
static const char *TAG = "ps_light";

/** Render rate in frames per second. */
#define PD_LIGHT_FPS 30
/** Render period in milliseconds; 33 ms is close to 30 frames per second. */
#define PD_LIGHT_FRAME_MS 33
/** Crossfade duration in microseconds for an ordinary change. */
#define PD_FADE_US 400000
/** Duration in microseconds of the channel-order color test, 15 s. */
#define PD_COLOR_TEST_US (15 * 1000000LL)
/** Duration in microseconds of one boot-check wipe, 500 ms. */
#define PD_BOOT_WIPE_US 500000
/** Duration in microseconds of the whole boot check: three wipes, 1.5 s. */
#define PD_BOOT_US (3 * PD_BOOT_WIPE_US)
/** Duration in microseconds in which one boot-check wipe fills the bar, 80 percent of the wipe. */
#define PD_BOOT_FILL_US (PD_BOOT_WIPE_US * 4 / 5)
/** RMT symbols of the ring channel when it is the only strip: two memory blocks on the ESP32-C3. */
#define PD_RMT_SYMBOLS_SOLO 64
/**
 * RMT symbols per channel when the product has a logo strip too. One ESP32-C3 TX memory block holds
 * 48 symbols, and 64 symbols take two blocks, so a second TX channel could fail to allocate. The stock
 * Jetpack firmware uses 48 on both channels.
 */
#define PD_RMT_SYMBOLS_PAIR 48

/** Serializes the command block, the published status, and the published frame. */
static SemaphoreHandle_t s_lock;
/** LED strip driver handle. Created once by pd_light_start(). */
static led_strip_handle_t s_strip;
/** Render task handle. */
static TaskHandle_t s_task;
/** Commands from other tasks. Protected by s_lock. */
static pd_light_cmd_t s_cmd;
/** Status copy returned by pd_light_status(). Protected by s_lock. */
static pd_light_status_t s_status;
/** Frame returned by pd_light_frame(), before gamma and the channel order. Protected by s_lock. */
static pd_fx_frame_t s_pub_frame;
/** Set by pd_light_apply() to reload the settings on the next frame. Protected by s_lock. */
static bool s_reload;

/** Settings copy used for every frame. Only the render task reads and writes it. */
static pd_settings_t s_cfg;
/** Printer snapshot of the current frame. */
static pd_printer_snapshot_t s_snap;
/** Policy state of the light engine. Only the render task reads and writes it, through pd_light_step(). */
static pd_light_model_t s_model;
/** True when the last published status already reported the finished hold. Logs its start once. */
static bool s_hold_logged;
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
/** Main-string frame after gamma, brightness, gain, reverse, and the crossfade, before the current limit. */
static pd_fx_frame_t s_main_lit;
/** Logo frame after gamma and brightness, before the current limit. */
static pd_fx_frame_t s_logo_lit;
/** Logo driver arguments last written to the logo strip. */
static pd_rgb_t s_logo_tx[PD_LED_MAX];
/** Pixel count of s_logo_tx, 0 when the next frame must refresh the logo strip. */
static size_t s_logo_tx_count;

/** Physical byte position of red, green, and blue for the six color orders. */
static const uint8_t k_order_pos[6][3] = {
    {1, 0, 2}, /**< GRB. */
    {0, 1, 2}, /**< RGB. */
    {1, 2, 0}, /**< BRG. */
    {0, 2, 1}, /**< RBG. */
    {2, 0, 1}, /**< GBR. */
    {2, 1, 0}, /**< BGR. */
};

/** Compares two light status copies field by field. */
static bool status_equal(const pd_light_status_t *a, const pd_light_status_t *b)
{
    return a->power == b->power && a->standby == b->standby && a->state == b->state &&
           a->finish_hold == b->finish_hold && a->preview == b->preview &&
           a->preview_state == b->preview_state && a->preview_left_s == b->preview_left_s &&
           a->color_test == b->color_test && a->stream == b->stream;
}

/** Reloads the settings copy when pd_light_apply() or a settings change asked for it. */
static void reload_settings(void)
{
    /* True when the settings must be copied again. Set by pd_light_apply(), cleared here. */
    bool due;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    due = s_reload;
    s_reload = false;
    xSemaphoreGive(s_lock);
    if (!due) {
        return;
    }

    /* Copy the settings without the light lock; pd_settings_get takes its own lock. */
    pd_settings_t cfg;
    pd_settings_get(&cfg);
    pd_light_sanitize(&cfg, pd_product()->audio != NULL);

    /* A different pixel count invalidates the frame that is on the strip. */
    if (cfg.light.led_count != s_cfg.light.led_count) {
        s_tx_count = 0;
        /* The driver sends its whole buffer, so pixels past a smaller count must be cleared. */
        s_clear_tail = true;
    }
    s_cfg = cfg;
    ESP_LOGD(TAG, "settings: %u LEDs, brightness %u, %u mA",
             (unsigned)cfg.light.led_count, (unsigned)cfg.light.brightness, (unsigned)cfg.light.current_ma);
}

/** Renders the fixed patterns of one plan, or the profile or music frame that the plan selects. */
static void render_plan(pd_fx_frame_t *out, const pd_light_plan_t *plan, const pd_profile_t *profile,
                        const pd_fx_params_t *params)
{
    /* The pixel count from the settings. */
    size_t n = s_cfg.light.led_count;
    /* The first pixel of the green third of the color test. */
    size_t green_start;
    /* The first pixel of the blue third of the color test. */
    size_t blue_start;

    switch (plan->kind) {
    case PD_PLAN_BLACK:
        out->count = n;
        memset(out->px, 0, n * sizeof(out->px[0]));
        break;
    case PD_PLAN_BOOT: {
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
    case PD_PLAN_OTA:
        /* A dim blue pixel on every other LED shows that an upload is running. */
        out->count = n;
        memset(out->px, 0, n * sizeof(out->px[0]));
        /* The index walks the bar and lights every other pixel. */
        for (size_t i = 0; i < n; i += 2) {
            out->px[i].b = 255;
        }
        break;
    case PD_PLAN_COLOR_TEST:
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
    case PD_PLAN_MUSIC:
        /* The music renderer runs every frame, because the sound level and beat sequence change. */
        pd_fx_music(out, n, &s_cfg.light.music, &s_audio, params->time_ms, &s_music_state);
        break;
    case PD_PLAN_STREAM: {
        /* Received pixels that fit on the bar. */
        size_t copy = s_stream_count < n ? s_stream_count : n;

        out->count = n;
        memset(out->px, 0, n * sizeof(out->px[0]));
        memcpy(out->px, s_stream_px, copy * sizeof(out->px[0]));
        break;
    }
    case PD_PLAN_ERROR:
    case PD_PLAN_PROFILE:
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
 * Renders the main string of this frame into lit: gamma, brightness, gain, reverse, and the ring
 * map, then the crossfade blend. Stores the result in s_out for the next fade. The caller applies
 * the shared current limit and writes the strip. A bar's color test is never mapped, so its colors
 * always read from the cable end. A ring's color test follows the ring map, which keeps each third
 * contiguous on the wire. fade_t 255 means no crossfade.
 */
static void main_output(const pd_light_plan_t *plan, const pd_fx_frame_t *frame, uint8_t fade_t,
                        pd_fx_frame_t *lit)
{
    /* Master brightness times profile brightness, 0..10000. */
    uint32_t pct = (uint32_t)s_cfg.light.brightness * plan->brightness;
    /* Channel multiplier, 0..255. */
    uint32_t mul = pct * 255u / 10000u;
    /* True when the frame keeps the physical order. */
    bool direct = plan->kind == PD_PLAN_COLOR_TEST && !pd_product()->ring;

    mul = mul * plan->gain / 255u;
    /* A corrupt profile brightness must not wrap the 8-bit channel math. */
    if (mul > 255u) {
        mul = 255u;
    }
    lit->count = frame->count;
    if (plan->kind == PD_PLAN_STREAM) {
        /* Received pixels are display values already, so the master brightness alone scales them. */
        uint32_t master = (uint32_t)s_cfg.light.brightness * 255u / 100u;

        for (size_t i = 0; i < lit->count; i++) {
            /* The source pixel of this output position after the reverse flag and the ring wiring. */
            const pd_rgb_t *in = &frame->px[direct ? i : source_pixel(i, lit->count, s_cfg.light.reverse)];

            lit->px[i].r = (uint8_t)(((uint32_t)in->r * master + 127u) / 255u);
            lit->px[i].g = (uint8_t)(((uint32_t)in->g * master + 127u) / 255u);
            lit->px[i].b = (uint8_t)(((uint32_t)in->b * master + 127u) / 255u);
        }
    } else {
        /* The index walks the frame for the gamma and brightness pass. */
        for (size_t i = 0; i < lit->count; i++) {
            /* The source pixel of this output position after the reverse flag and the ring wiring. */
            const pd_rgb_t *in = &frame->px[direct ? i : source_pixel(i, lit->count, s_cfg.light.reverse)];

            lit->px[i].r = (uint8_t)(((uint32_t)pd_fx_gamma(in->r) * mul + 127u) / 255u);
            lit->px[i].g = (uint8_t)(((uint32_t)pd_fx_gamma(in->g) * mul + 127u) / 255u);
            lit->px[i].b = (uint8_t)(((uint32_t)pd_fx_gamma(in->b) * mul + 127u) / 255u);
        }
    }
    /* During a crossfade, the held output keeps the scaling of the plan that produced it. */
    if (fade_t < 255u && s_out_from.count == lit->count) {
        pd_fx_crossfade(lit, &s_out_from, lit, fade_t);
    }
    s_out = *lit;
}

/**
 * Renders the logo of this frame from the logo settings into lit. The logo ignores the master
 * power, standby, printer state, and DDP. It is dark while the OTA pattern or the color test runs.
 * It publishes the effect frame for the UI, before gamma and the channel order. The caller applies
 * the shared current limit and writes the strip.
 */
static void logo_output(const pd_light_cmd_t *cmd, int64_t now_us, pd_fx_frame_t *lit)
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
        lit->count = 0;
        return;
    }
    dark = !s_cfg.light.logo.power || cmd->ota || cmd->color_test;
    if (dark) {
        lit->count = n;
        memset(lit->px, 0, n * sizeof(lit->px[0]));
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
        pd_fx_render(lit, &prof, &params);
    }

    /* The UI draws the logo from this copy, before gamma and the channel order. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_pub_logo = *lit;
    xSemaphoreGive(s_lock);

    mul = (uint32_t)s_cfg.light.logo.brightness * 255u / 100u;
    /* The index walks the logo for the gamma and brightness pass. */
    for (size_t i = 0; i < lit->count; i++) {
        lit->px[i].r = (uint8_t)(((uint32_t)pd_fx_gamma(lit->px[i].r) * mul + 127u) / 255u);
        lit->px[i].g = (uint8_t)(((uint32_t)pd_fx_gamma(lit->px[i].g) * mul + 127u) / 255u);
        lit->px[i].b = (uint8_t)(((uint32_t)pd_fx_gamma(lit->px[i].b) * mul + 127u) / 255u);
    }
}

/**
 * Writes one current-limited frame to a strip in the configured channel order. Skips a frame the
 * strip already shows, unless always is true (music frames change every time). The main strip also
 * clears the driver tail once after the count changes; pass NULL for clear_tail on the logo, which
 * has no tail. Updates the cache on success.
 */
static void strip_write(led_strip_handle_t strip, const pd_fx_frame_t *lit, pd_rgb_t *cache, size_t *cache_count,
                        bool always, bool *clear_tail)
{
    /* Driver arguments after the channel-order mapping. */
    pd_rgb_t arg[PD_LED_MAX];
    /* Byte position table of the selected color order. */
    const uint8_t *pos = k_order_pos[s_cfg.light.color_order];

    if (strip == NULL || lit->count == 0) {
        return;
    }
    /* The index walks the frame for the channel-order pass. */
    for (size_t i = 0; i < lit->count; i++) {
        /* The wire bytes of the pixel before the driver layout. */
        uint8_t wire[3];

        wire[pos[0]] = lit->px[i].r;
        wire[pos[1]] = lit->px[i].g;
        wire[pos[2]] = lit->px[i].b;
        /* The driver is configured for GRB, so byte 0 carries green and byte 1 red. */
        arg[i].r = wire[1];
        arg[i].g = wire[0];
        arg[i].b = wire[2];
    }

    /* Music output is written on every frame; the other plans skip a frame that is already shown. */
    if (!always && lit->count == *cache_count && memcmp(arg, cache, lit->count * sizeof(arg[0])) == 0) {
        return;
    }
    /* Pixels past the configured count go dark once after the count changes. */
    if (clear_tail != NULL && *clear_tail) {
        /* True while every tail pixel write has succeeded. */
        bool tail_ok = true;
        /* The index walks the unused tail of the driver buffer. */
        for (size_t i = lit->count; i < PD_LED_MAX; i++) {
            /* Result of one tail pixel write. */
            esp_err_t terr = led_strip_set_pixel(strip, i, 0, 0, 0);
            if (terr != ESP_OK) {
                ESP_LOGW(TAG, "tail pixel %u rejected: %s", (unsigned)i, esp_err_to_name(terr));
                tail_ok = false;
                break;
            }
        }
        /* A failed tail write keeps the flag set, so the next frame tries the clear again. */
        if (tail_ok) {
            *clear_tail = false;
        }
    }
    /* The index walks the strip for the pixel writes. */
    for (size_t i = 0; i < lit->count; i++) {
        /* Result of one pixel write. */
        esp_err_t err = led_strip_set_pixel(strip, i, arg[i].r, arg[i].g, arg[i].b);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "pixel %u rejected: %s", (unsigned)i, esp_err_to_name(err));
            return;
        }
    }
    /* Result of the strip refresh. */
    esp_err_t err = led_strip_refresh(strip);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "refresh failed: %s", esp_err_to_name(err));
        return;
    }
    memcpy(cache, arg, lit->count * sizeof(arg[0]));
    /* A pending tail clear marks the cache empty, so the next frame writes the strip again. */
    *cache_count = (clear_tail != NULL && *clear_tail) ? 0 : lit->count;
}
/**
 * Stores the status of this frame and touches the state version when something changed. The render
 * task is the only writer of s_status. Previews and the color test write only the command block,
 * so the next frame (at most 33 ms later) publishes their status here.
 */
static void publish_status(const pd_light_status_t *next)
{
    /* True when the stored status differs from the new one. */
    bool changed;

    if (next == NULL) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    changed = !status_equal(&s_status, next);
    if (changed) {
        s_status = *next;
    }
    xSemaphoreGive(s_lock);
    if (changed) {
        pd_state_touch();
    }
}

/** Renders, fades, and outputs one frame, then publishes the light status. */
/**
 * Scales the main frame and the logo frame for output, applies the one current budget of both strips, and writes them.
 * Both frames render before the limit, because the budget covers the ring and the logo together. A logo strip that
 * failed at boot (s_logo_strip NULL) draws none of the budget, so the ring keeps all of it. Render task only.
 */
static void output_frames(const pd_light_plan_t *plan, const pd_fx_frame_t *frame, uint8_t fade_t, const pd_light_cmd_t *cmd,
                          int64_t now_us)
{
    /* Frames for the shared current limit: the ring, then the logo when its strip runs. */
    pd_fx_frame_t *frames[2] = {&s_main_lit, &s_logo_lit};

    main_output(plan, frame, fade_t, &s_main_lit);
    logo_output(cmd, now_us, &s_logo_lit);
    pd_fx_limit_many(frames, s_logo_strip != NULL ? 2 : 1, s_cfg.light.current_ma);
    strip_write(s_strip, &s_main_lit, s_tx, &s_tx_count, plan->kind == PD_PLAN_MUSIC, &s_clear_tail);
    if (s_logo_strip != NULL) {
        strip_write(s_logo_strip, &s_logo_lit, s_logo_tx, &s_logo_tx_count, false, NULL);
    }
}

static void render_once(int64_t now_us)
{
    /* Commands copied for the frame decision. */
    pd_light_cmd_t cmd;
    /* Policy inputs and outputs of this frame. */
    pd_light_inputs_t in;
    pd_light_out_t out;
    /* Inputs of the effect engine for this frame. */
    pd_fx_params_t params;
    /* The freshly rendered frame before the fade. */
    pd_fx_frame_t target;
    /* The profile with the effective speed, rendered for a profile plan. */
    pd_profile_t shown;
    /* The part-cooling fan percent for the speed, -1 unless the link is live and the fan is known. */
    int fan;
    /* Blend weight of the new frame for this frame, 0..254 during a crossfade, 255 without one. */
    uint8_t fade_t = 255;

    reload_settings();
    pd_printer_get(&s_snap);
    /* The sound features are read once per frame, before the plan decision. A product without a microphone has no audio task. */
    if (pd_product()->audio != NULL) {
#ifdef PD_HAS_AUDIO
        pd_audio_level(&s_audio);
#else
        memset(&s_audio, 0, sizeof(s_audio));
#endif
    } else {
        memset(&s_audio, 0, sizeof(s_audio));
    }
    /* The receiver frame is read once per frame into a static buffer, never on the task stack. */
    s_stream_count = pd_ddp_frame(s_stream_px, PD_LED_MAX);

    /* The policy (choose_plan with update_hold, update_standby, and update_progress) runs in pd_light_step. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    pd_light_cmd_expire(&s_model, &s_cfg, &s_snap, &s_cmd, now_us);
    cmd = s_cmd;
    xSemaphoreGive(s_lock);

    in.cfg = &s_cfg;
    in.snap = &s_snap;
    in.cmd = cmd;
    in.activity_us = pd_activity_time();
    in.stream_count = s_stream_count;
    pd_light_step(&s_model, &in, now_us, &out);

    /* The music renderer starts a new stream when the plan enters music mode. */
    if (out.music_reset) {
        memset(&s_music_state, 0, sizeof(s_music_state));
    }

    /* A source change starts a crossfade; a change with a count mismatch, or into or out of an
     * error, cuts instead. Keeping the plan keeps a running fade going. */
    if (out.fade == PD_FADE_START && s_frame.count == s_cfg.light.led_count) {
        s_fade_from = s_frame;
        s_out_from = s_out;
        s_fade_start_us = now_us;
        s_fade_active = true;
    } else if (out.fade != PD_FADE_KEEP) {
        s_fade_active = false;
    }

    params.count = s_cfg.light.led_count;
    params.time_ms = (uint32_t)(now_us / 1000);
    params.progress = out.progress;
    /* A stale or dead link keeps the last temperatures, which no longer describe the printer. */
    params.nozzle = s_snap.link == PD_LINK_LIVE ? s_snap.nozzle : NAN;
    params.nozzle_target = s_snap.link == PD_LINK_LIVE ? s_snap.nozzle_target : NAN;
    params.bed = s_snap.link == PD_LINK_LIVE ? s_snap.bed : NAN;
    params.bed_target = s_snap.link == PD_LINK_LIVE ? s_snap.bed_target : NAN;
    memset(&shown, 0, sizeof(shown));
    if ((out.plan.kind == PD_PLAN_PROFILE || out.plan.kind == PD_PLAN_ERROR) && out.plan.profile != NULL) {
        if (pd_product()->fan_gpio >= 0) {
            /* The local PWM measurement, -1 until the first cycle was measured. */
            fan = pd_fan_percent();
        } else {
            /* A stale or dead link keeps the last fan value, which no longer describes the printer. */
            fan = s_snap.link == PD_LINK_LIVE ? s_snap.fan : -1;
        }
        shown = *out.plan.profile;
        shown.speed = pd_fx_effective_speed(out.plan.profile->speed, out.plan.profile->speed_fan, fan);
        /* A different profile keeps the offset but does not align the position. */
        if (out.plan.profile != s_anim_profile) {
            pd_fx_clock_break(&s_anim_clock);
        }
        s_anim_profile = out.plan.profile;
        params.time_ms = pd_fx_clock_tick(&s_anim_clock, params.time_ms, shown.fx, shown.speed);
    } else {
        /* A fixed pattern or black frame ends the continuity. */
        pd_fx_clock_break(&s_anim_clock);
        s_anim_profile = NULL;
    }
    render_plan(&target, &out.plan, &shown, &params);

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

    output_frames(&out.plan, &target, fade_t, &cmd, now_us);

    /* The hold log moved here from the policy: the shell owns the log, the model owns the clock. */
    if (out.status.finish_hold && !s_hold_logged) {
        ESP_LOGI(TAG, "finished hold started for %u min", (unsigned)s_cfg.light.finish_hold_min);
    }
    s_hold_logged = out.status.finish_hold;
    publish_status(&out.status);

    /* The OTA plan is not music, so OTA stops capture. */
    if (pd_product()->audio != NULL) {
#ifdef PD_HAS_AUDIO
        pd_audio_want(out.want_audio);
#endif
    }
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
    pd_light_sanitize(&cfg, pd_product()->audio != NULL);
    s_cfg = cfg;
    pd_light_model_init(&s_model);
    s_pub_frame.count = 0;
    /* The first status is valid before the render task draws its first frame. */
    s_status.power = cfg.light.power;
    s_status.state = PD_ST_IDLE;
    /* The first frame reloads the settings through the same path as every later change. */
    s_reload = true;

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
    pd_light_sanitize(&cfg, pd_product()->audio != NULL);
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
    /* The next frame publishes the preview status; the command block is the only writer here. */
    xSemaphoreGive(s_lock);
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
    xSemaphoreGive(s_lock);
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
    /* The next frame publishes the color test status; the command block is the only writer here. */
    xSemaphoreGive(s_lock);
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
