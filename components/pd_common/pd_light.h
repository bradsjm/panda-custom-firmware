/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Light types and light module contracts: effects, profiles, light states, LED limits, light status,
 * the engine, fan, DDP receiver, and audio input.
 *
 * Standalone: this header does not include pd.h. pd.h includes it, so every module that includes
 * pd.h still sees these declarations. Owner: light extension.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/** Second LED string of a product: a small logo light with its own profile. */
typedef struct {
    int gpio;         /**< WS2812 data GPIO of the logo string. */
    uint8_t count;    /**< Fixed logo pixel count, 1..PD_LED_MAX. Not a setting. */
    uint32_t fx_mask; /**< Effects the logo offers, one PD_FX_BIT() per effect. */
} pd_logo_hw_t;

/** Largest LED count accepted by settings. */
#define PD_LED_MAX 100
/** Standby timeout that disables standby. */
#define PD_STANDBY_OFF_MIN 0
/** Smallest nonzero standby timeout in minutes: 1..4 min never trigger, so the codec refuses them. */
#define PD_STANDBY_MIN_ON_MIN 5
/** Largest standby timeout in minutes. */
#define PD_STANDBY_MAX_MIN 240
/** Smallest LED current budget in mA. */
#define PD_CURRENT_MIN_MA 100
/** Largest LED current budget in mA. */
#define PD_CURRENT_MAX_MA 1200

/** Microphone codec pins of a product. The ES8311 answers on the I2C bus; capture uses I2S. */
typedef struct {
    int i2c_sda;  /**< I2C data GPIO of the codec bus. */
    int i2c_scl;  /**< I2C clock GPIO of the codec bus. */
    int i2s_mclk; /**< I2S master clock output to the codec. */
    int i2s_bclk; /**< I2S bit clock output to the codec. */
    int i2s_ws;   /**< I2S word select output to the codec. */
    int i2s_din;  /**< I2S data input from the codec ADC. */
} pd_audio_hw_t;

/** Light mode. Order is the wire order. */
typedef enum {
    PD_MODE_PRINTER = 0, /**< Per-state profiles follow the printer phase. Needed with a printer source (Bambu or Home Assistant). */
    PD_MODE_MANUAL = 1,  /**< One manual profile (My color). Only with source none or ddp. */
    PD_MODE_MUSIC = 2,   /**< The music profile follows the microphone. Only with source none. */
} pd_mode_t;

/** Music effects. Order is the wire order: "pulse", "level", "beat", "bloom", "rings", "flow", "spark". */
typedef enum {
    PD_MFX_PULSE = 0, /**< The whole bar follows the sound level. */
    PD_MFX_LEVEL,     /**< A level bar from the strip start, with a falling peak pixel. */
    PD_MFX_BEAT,      /**< A flash on each beat that fades. */
    PD_MFX_BLOOM,     /**< A level bar from the center outward to both ends, with a hue gradient toward the ends. */
    PD_MFX_RINGS,     /**< Each beat sends a ring from the center outward to both ends. */
    PD_MFX_FLOW,      /**< Pixels colored by loudness stream from the center outward to both ends. */
    PD_MFX_SPARK,     /**< Random sparks: denser when loud, a burst on each beat, each spark fades. */
    PD_MFX_COUNT,
} pd_music_fx_t;

/** Base color source of every music effect. Order is the wire order: "fixed", "beat", "rainbow". */
typedef enum {
    PD_MPAL_FIXED = 0, /**< The profile color. */
    PD_MPAL_BEAT,      /**< The profile color with its hue stepped on each beat. */
    PD_MPAL_RAINBOW,   /**< The hue drifts through the wheel over time, with a step on each beat. */
    PD_MPAL_COUNT,
} pd_music_palette_t;

/**
 * Light effects. The first seven match the stock firmware; the next two are temperature bars
 * (hotend and bed); then the Cylon scanner and three chase effects; then four theme effects,
 * dual heat, and three logo-only effects. Order is the wire order.
 */
typedef enum {
    PD_FX_STATIC = 0,
    PD_FX_BREATHING,
    PD_FX_STROBE,
    PD_FX_WAVE,
    PD_FX_MARQUEE,
    PD_FX_COLOR_CYCLE,
    PD_FX_RAINBOW,
    PD_FX_TEMPERATURE, /**< A waving temperature bar from the hotend (nozzle) temperature and target. */
    PD_FX_THERMOMETER, /**< A waving temperature bar from the bed temperature and target. */
    PD_FX_CYLON, /**< A Cylon scanner: one head sweeps back and forth with a fading tail. */
    PD_FX_CHASE, /**< One head with a fading tail runs from pixel 0 to the last pixel and wraps, once per period. */
    PD_FX_TWIN_CHASE, /**< Two chase heads half a strip apart. */
    PD_FX_RAINBOW_CHASE, /**< A chase whose color turns once through the hue wheel per period. */
    PD_FX_LAGOON, /**< Theme Lagoon: fixed per-state palette with aqua waves and smooth flow. */
    PD_FX_SUNSET, /**< Theme Sunset: fixed per-state palette with a warm gradient and glow. */
    PD_FX_ARCADE, /**< Theme Arcade: fixed per-state palette with stepped violet and cyan accents. */
    PD_FX_PRISM, /**< Theme Prism: fixed per-state palette with a shifting rainbow. */
    PD_FX_DUAL_HEAT, /**< Bed and nozzle heating bars with a one-time ready marker when both are at target. */
    PD_FX_MATCH_THEME, /**< Logo matches the selected printing theme with white lettering. Logo only. */
    PD_FX_SWEEP, /**< Logo sweep: one letter lights at a time in sequence. Logo only. */
    PD_FX_REVEAL, /**< Logo reveal: letters light in turn and stay lit for the cycle. Logo only. */
    PD_FX_COUNT,
} pd_fx_t;

/** Bit of one effect in a product effect mask. */
#define PD_FX_BIT(fx) (1u << (unsigned)(fx))

/** Runs the light action of a short button press: toggles the master power through the settings path. */
void pd_light_button_short(void);

/** Light states that own an editable profile. Order is the wire order. */
typedef enum {
    PD_ST_IDLE = 0,
    PD_ST_PREPARING,
    PD_ST_HEATING, /**< The preparing phase while a heater is still heating up. */
    PD_ST_PRINTING,
    PD_ST_PAUSED,
    PD_ST_FINISHED,
    PD_ST_ERROR,
    PD_ST_COUNT,
} pd_state_id_t;

/** One 8-bit RGB color. */
typedef struct {
    uint8_t r; /**< Red channel. */
    uint8_t g; /**< Green channel. */
    uint8_t b; /**< Blue channel. */
} pd_rgb_t;

/** One light profile: what the bar shows for one state or for manual mode. */
typedef struct {
    pd_fx_t fx;          /**< Effect. */
    pd_rgb_t color;      /**< Main color. */
    uint8_t brightness;  /**< Profile brightness, 0..100 percent of the master brightness. */
    uint8_t speed;       /**< Animation speed, 1..100. Maps to an animation period. */
    bool speed_fan;      /**< Follow the printer part-cooling fan: speed is then the minimum. */
    bool fill;           /**< Printing only: fill the bar with job progress when known. */
    pd_rgb_t rest;       /**< Printing fill only: color of the part not done yet. */
} pd_profile_t;

/** The music-mode profile. */
typedef struct {
    pd_music_fx_t fx;    /**< Music effect. */
    pd_rgb_t color;      /**< Main color, and the start hue of the beat and rainbow palettes. */
    pd_music_palette_t palette; /**< Base color source. */
    uint8_t brightness;  /**< Profile brightness, 0..100 percent of the master brightness. */
    uint8_t speed;       /**< Response speed 1..100: how fast the light falls after a sound. */
    uint8_t sensitivity; /**< 1..100. 50 maps typical music to the full range; higher reacts to quieter sound. */
} pd_music_t;

/** LED channel order on the wire. Stock and P2 use GRB; V1 order is not yet confirmed. */
typedef enum {
    PD_ORDER_GRB = 0,
    PD_ORDER_RGB,
    PD_ORDER_BRG,
    PD_ORDER_RBG,
    PD_ORDER_GBR,
    PD_ORDER_BGR,
} pd_color_order_t;

/** Light settings section of the persisted settings. Stored under the "light" key of the settings record. */
typedef struct {
    bool power;                       /**< Master light on/off. */
    pd_mode_t mode;                   /**< Printer with a printer source, manual or music with source none, manual with source ddp. */
    uint8_t brightness;               /**< Master brightness 0..100. Default 50. */
    pd_profile_t manual;              /**< Manual-mode profile. */
    pd_profile_t state[PD_ST_COUNT];  /**< Per-state profiles for printer status mode. */
    pd_music_t music;                 /**< Music-mode profile. */
    struct {
        bool power;                   /**< Logo on/off, independent of the master power. Default true. */
        pd_fx_t fx;                   /**< Logo effect, one of the product logo fx_mask. Default static. */
        pd_rgb_t color;               /**< Logo color. Default #ffffff. */
        uint8_t brightness;           /**< Logo brightness 0..100 of full scale. Default 50. */
        uint8_t speed;                /**< Logo animation speed 1..100. Default 50. */
    } logo;                           /**< Logo light. Used and exposed only when pd_product()->logo is set. */
    bool idle_music;                  /**< Printer mode with a live link: shows the music profile in place of the idle light. The no-data lights keep precedence. Default false. */
    bool reverse;                     /**< Reverse the strip direction. */
    uint16_t standby_min;             /**< Idle minutes before standby. 0 disables. Default 120. */
    uint16_t finish_hold_min;         /**< Finished-light hold in minutes. Default 15. Ignored while finish_until_next is set. */
    bool finish_until_next;           /**< The finished light holds until the next job, without a time limit. Default false. */
    uint8_t led_count;                /**< LED count 1..PD_LED_MAX. Default 25. */
    pd_color_order_t color_order;     /**< LED channel order. Default GRB. */
    uint16_t current_ma;              /**< LED current budget, 100..1200 mA. Default 600. */
} pd_light_settings_t;

/* ------------------------------------------------------------------------------------------
 * Name tables (implemented in pd_light_names.c). Wire names used in JSON and HA.
 * ---------------------------------------------------------------------------------------- */

/** Returns the wire name of an effect, for example "breathing". */
const char *pd_fx_name(pd_fx_t fx);
/** Parses an effect wire name. Returns false for an unknown name. */
bool pd_fx_parse(const char *name, pd_fx_t *out);
/** Returns the wire name of a light state, for example "printing". */
const char *pd_state_name(pd_state_id_t st);
/** Parses a light state wire name. Returns false for an unknown name. */
bool pd_state_parse(const char *name, pd_state_id_t *out);
/** Returns the wire name of a music effect, for example "pulse". */
const char *pd_music_fx_name(pd_music_fx_t fx);
/** Parses a music effect wire name. Returns false for an unknown name. */
bool pd_music_fx_parse(const char *name, pd_music_fx_t *out);
/** Returns the wire name of a music palette, for example "rainbow". */
const char *pd_music_palette_name(pd_music_palette_t pal);
/** Parses a music palette wire name. Returns false for an unknown name. */
bool pd_music_palette_parse(const char *name, pd_music_palette_t *out);
/** Returns the wire name of a light mode, for example "manual". */
const char *pd_mode_name(pd_mode_t mode);

/** Returns true when two profiles hold the same values. */
static inline bool profile_equal(const pd_profile_t *a, const pd_profile_t *b)
{
    return a->fx == b->fx && a->color.r == b->color.r && a->color.g == b->color.g &&
           a->color.b == b->color.b && a->brightness == b->brightness && a->speed == b->speed &&
           a->fill == b->fill && a->speed_fan == b->speed_fan && a->rest.r == b->rest.r &&
           a->rest.g == b->rest.g && a->rest.b == b->rest.b;
}

/** Returns true when two music profiles hold the same values. */
static inline bool music_equal(const pd_music_t *a, const pd_music_t *b)
{
    return a->fx == b->fx && a->color.r == b->color.r && a->color.g == b->color.g &&
           a->color.b == b->color.b && a->palette == b->palette && a->brightness == b->brightness &&
           a->speed == b->speed && a->sensitivity == b->sensitivity;
}

/* ------------------------------------------------------------------------------------------
 * Light engine (pd_light.c and pd_fx.c, owner: light)
 * ---------------------------------------------------------------------------------------- */

/** Light status for the UI and HA. */
typedef struct {
    bool power;                 /**< Master power setting. */
    bool standby;               /**< Standby is active (light off while idle). */
    pd_state_id_t state;        /**< Profile the bar shows now in printer mode. */
    bool finish_hold;           /**< The finished hold is running. */
    bool preview;               /**< A preview is running. */
    pd_state_id_t preview_state;/**< State being previewed. */
    uint16_t preview_left_s;    /**< Seconds left in the preview. */
    bool color_test;            /**< The channel-order test is running. */
    bool stream;                /**< True while a received DDP frame drives the bar. */
} pd_light_status_t;

/** Initializes the LED driver on GPIO5 and starts the 30 fps render task. */
esp_err_t pd_light_start(void);
/**
 * Initializes the LED driver and writes one static safe-mode frame, without the render task.
 * The frame is dim amber on every fifth LED. It uses the configured LED count and color order.
 */
esp_err_t pd_light_start_safe(void);
/** Reloads light settings. Non-blocking. */
void pd_light_apply(void);
/** Copies the light status. */
void pd_light_status(pd_light_status_t *out);
/** Shows one state for the given seconds (1..60). Does not change settings or the snapshot. */
esp_err_t pd_light_preview(pd_state_id_t st, uint16_t seconds);
/** Stops a running preview or color test. */
void pd_light_preview_stop(void);
/** Shows red, green, and blue thirds at low brightness for 15 s to check channel order. */
esp_err_t pd_light_color_test(void);
/** Shows a static low-brightness pattern while an OTA upload runs. Pass false to resume. */
void pd_light_ota_mode(bool on);
/** Copies the current frame as RGB after effects, before gamma and order. Returns the LED count. */
size_t pd_light_frame(pd_rgb_t *out, size_t max);
/** Copies the current logo frame as RGB after effects, before gamma and order. Returns 0 without a logo. */
size_t pd_light_logo_frame(pd_rgb_t *out, size_t max);

/** Resets only the light group to defaults, sets the mode by the source (manual for none and ddp, else printer), and saves. */
esp_err_t pd_settings_reset_lighting(void);

/* ------------------------------------------------------------------------------------------
 * Local fan speed (pd_fan.c, owner: light). Used only when pd_product()->fan_gpio >= 0.
 * ---------------------------------------------------------------------------------------- */

/** Starts the PWM duty measurement on pd_product()->fan_gpio. Returns ESP_ERR_NOT_SUPPORTED when it is -1. */
esp_err_t pd_fan_start(void);
/** Returns the measured fan PWM duty as 0..100 percent, or -1 when not started. A steady low is 0, a steady high 100. */
int pd_fan_percent(void);

/* ------------------------------------------------------------------------------------------
 * DDP receiver (pd_ddp.c, owner: ddp)
 * ---------------------------------------------------------------------------------------- */

/** UDP port of the DDP receiver. WLED and other DDP senders use 4048. */
#define PD_DDP_PORT 4048
/** Time in microseconds after the last committed frame when the stream ends. Matches the WLED default of 2.5 s. */
#define PD_DDP_TIMEOUT_US 2500000LL

/** Starts the receiver when on is true, else stops it and clears its frames. Non-blocking. Idempotent. */
void pd_ddp_apply(bool on);
/**
 * Copies the latest committed frame when it is less than PD_DDP_TIMEOUT_US old.
 * Copies min(max, PD_LED_MAX) pixels and returns that count. Returns 0 when no stream is active.
 */
size_t pd_ddp_frame(pd_rgb_t *out, size_t max);

/* ------------------------------------------------------------------------------------------
 * Audio input (pd_audio.c, pd_audio_dsp.c, owner: audio). Microphone capture, sound features, diagnostics.
 * ---------------------------------------------------------------------------------------- */

/** Starts the audio task. It finds the codec at boot and captures only while the light shows music. */
esp_err_t pd_audio_start(void);
/**
 * Clears the level statistics now. A gain_db other than -1 also queues a microphone gain change
 * (0..42 dB in 6 dB steps); the audio task applies it before its next block and starts a new window.
 * Returns ESP_ERR_INVALID_ARG for an unsupported gain and ESP_ERR_INVALID_STATE when capture is not running.
 */
esp_err_t pd_audio_reset(int gain_db);
/** Returns the GET /api/audio document (docs/API.md). Caller frees it with free(). NULL when out of memory. */
char *pd_audio_diag_json(void);

/** Sound features for the light engine, updated once per 16 ms audio block. */
typedef struct {
    bool live;         /**< True while capture runs and the values are fresh. */
    uint8_t level;     /**< Sound level after automatic gain and the noise gate, on a square-root scale, 0..255. */
    uint32_t beat_seq; /**< Increments on each detected beat. Compare with the last seen value. */
} pd_audio_level_t;

/** Copies the latest sound features. Lock-free for the render task; never blocks. */
void pd_audio_level(pd_audio_level_t *out);
/**
 * Sets whether the light shows music now. The render task calls it every frame with the policy
 * demand (pd_light_out_t.want_audio): capture runs only while the light shows music. Stored
 * lock-free for the audio task; never blocks.
 */
void pd_audio_want(bool on);
/**
 * Returns the microphone status for the state document: "off" (not in music mode, power off, or
 * an OTA upload runs), "running", or "failed" (the codec did not start).
 */
const char *pd_audio_state(void);
