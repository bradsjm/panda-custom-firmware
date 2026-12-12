/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Shared contracts for the Panda Status replacement firmware.
 *
 * Every module includes this header. Each module owns one .c file and implements only the
 * functions listed under its section. Cross-module calls use only these functions.
 * Wire contract: docs/API.md.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/* The family macro comes from the pd_common CMake export. Exactly one of the three must be set. */
#if (defined(PD_FAMILY_LIGHT) + defined(PD_FAMILY_POWER) + defined(PD_FAMILY_HEATER)) != 1
#error "Set exactly one of PD_FAMILY_LIGHT, PD_FAMILY_POWER, or PD_FAMILY_HEATER in the product CMakeLists.txt"
#endif

/** True when this build links the shared printer modules: the light and heater families. */
#if defined(PD_FAMILY_LIGHT) || defined(PD_FAMILY_HEATER)
#define PD_HAS_PRINTER 1
#endif

#ifdef PD_FAMILY_LIGHT
#include "pd_light.h"
#elif defined(PD_FAMILY_POWER)
#include "pwr_types.h"
#else
/* The heater family takes the pure Breath types and, below, the shared printer section. */
#include "breath_types.h"
#endif

/* Host unit builds compile the light modules without the component CMake, so the build never
 * defines PD_HAS_AUDIO there. The host stubs provide the audio symbols, so assume audio is
 * present when the firmware build did not decide. Firmware always defines ESP_PLATFORM. */
#if !defined(PD_HAS_AUDIO) && !defined(ESP_PLATFORM)
#define PD_HAS_AUDIO 1
#endif

/* ------------------------------------------------------------------------------------------
 * Build identity and fixed hardware
 * ---------------------------------------------------------------------------------------- */

/** Product family of a descriptor. The CMake family selection decides what is linked; the descriptor only states it. */
typedef enum {
    PD_FAMILY_ID_LIGHT = 0, /**< Light products: the light, printer, relay, DDP, and audio extension. */
    PD_FAMILY_ID_POWER = 1, /**< Power products: the relay and USB output, meter, and protection extension. */
    PD_FAMILY_ID_HEATER = 2, /**< Heater products: the chamber heater and filter controller. */
} pd_family_t;

/** Family constant of this build. A descriptor whose family differs from it is refused at startup. */
#ifdef PD_FAMILY_LIGHT
#define PD_FAMILY_ID_BUILD PD_FAMILY_ID_LIGHT
#elif defined(PD_FAMILY_POWER)
#define PD_FAMILY_ID_BUILD PD_FAMILY_ID_POWER
#else
#define PD_FAMILY_ID_BUILD PD_FAMILY_ID_HEATER
#endif

/** Product identity and hardware values. One constant instance lives in each product's app_main.c. */
typedef struct {
    pd_family_t family;           /**< Product family. Constant metadata that must match the build family. */
    const char *name;             /**< Display name: boot log, /api/info "product", mDNS instance, HA device name. */
    const char *model;            /**< HA device model. */
    const char *noun;             /**< Device noun of the recovery page, for example "light bar". */
    const char *stock_project;    /**< ESP-IDF project name of the stock firmware; marks the inactive slot as stock. */
    const char *stock_project_alt; /**< Second stock project name that an update and the inactive slot accept, NULL for none. */
    const char *hostname_default; /**< Factory hostname. */
    const char *ap_ssid_prefix;   /**< Factory hotspot SSID prefix; four MAC hex digits follow. */
    const char *ha_id;            /**< HA prefix of the base topic, discovery topic, device id, and unique ids. */
    const char *ha_origin_name;   /**< HA discovery origin name. */
    const char *ha_origin_url;    /**< HA discovery origin URL. */
#ifdef PD_FAMILY_LIGHT
    int led_gpio;                 /**< WS2812 data GPIO. */
#endif
    int button_gpio;              /**< BOOT button GPIO, active low with internal pull-up, -1 for none. */
#ifdef PD_FAMILY_LIGHT
    uint8_t led_count_default;    /**< Factory LED count, 1..PD_LED_MAX. */
    uint32_t fx_mask;             /**< Effects the main string offers in every profile, one PD_FX_BIT() per effect. */
    bool ring;                    /**< True when the main string is a closed ring. The UI draws it as a circle. */
    const pd_audio_hw_t *audio;   /**< Microphone codec pins, NULL when the product has no microphone. */
    const pd_logo_hw_t *logo;     /**< Logo string, NULL when the product has none. */
    int fan_gpio;                 /**< Part-cooling fan PWM input for the fan speed, -1 to use the printer report. */
#endif
} pd_product_t;

/** Stores the product descriptor. Call first, before any other pd_ function. The pointer must stay valid. */
void pd_product_set(const pd_product_t *product);
/** Returns the product descriptor set by pd_product_set(). */
const pd_product_t *pd_product(void);
/** Starts every shared module in dependency order for the given product. Called from app_main. */
void pd_start(const pd_product_t *product);
/** Default hotspot IPv4 address, the same as stock V1.0.1 and later. */
#define PD_AP_IP_DEFAULT "192.168.254.1"
/** Default hotspot password, the same as the stock firmware and its manual. */
#define PD_AP_PASS_DEFAULT "987654321"

/* ------------------------------------------------------------------------------------------
 * Shared value types
 * ---------------------------------------------------------------------------------------- */

/** Longest stored string lengths, including the terminating zero. */
enum {
    PD_LEN_HOST = 32,
    PD_LEN_SSID = 33,
    PD_LEN_PASS = 65,
    PD_LEN_NAME = 48,
    PD_LEN_SERIAL = 24,
    PD_LEN_IP = 16,
    PD_LEN_CODE = 16,
    PD_LEN_MODEL = 24,
    PD_LEN_BROKER = 64,
    PD_LEN_USER = 64,
    PD_LEN_LANG = 6,
};

/** Hotspot behavior. */
typedef enum {
    PD_AP_AUTO = 0,   /**< Hotspot on only when the station is not connected. Default. */
    PD_AP_ALWAYS = 1, /**< Hotspot always on. */
    PD_AP_OFF = 2,    /**< Hotspot off. The 5 s button hold still opens it until restart. */
} pd_ap_mode_t;

#if defined(PD_HAS_PRINTER)
#include "pd_printer.h"
#endif

#ifdef PD_FAMILY_LIGHT
/**
 * Returns the plain error for a light mode that the source does not allow, or NULL when the pair is valid.
 * The settings codec and the Home Assistant command path use the same rule and message.
 */
const char *pd_light_mode_error(pd_source_t src, pd_mode_t mode);
#endif

/** All persisted settings. Stored as one JSON record in NVS namespace "psfw". */
typedef struct {
    uint16_t version;                 /**< Settings schema version. Current value is 1. */

    char hostname[PD_LEN_HOST];       /**< mDNS and DHCP hostname. Default "pandastatus". */
    char lang[PD_LEN_LANG];           /**< UI language code, "en" or "zh". */
    bool setup_done;                  /**< True after the first-use setup finished. */

    char sta_ssid[PD_LEN_SSID];       /**< Home Wi-Fi SSID. Empty means not configured. */
    char sta_pass[PD_LEN_PASS];       /**< Home Wi-Fi password. */
    pd_ap_mode_t ap_mode;             /**< Hotspot behavior. */
    char ap_ssid[PD_LEN_SSID];        /**< Hotspot SSID. Default "PandaStatus-XXXX" from the MAC. */
    char ap_pass[PD_LEN_PASS];        /**< Hotspot password. Default PD_AP_PASS_DEFAULT. */
    char ap_ip[PD_LEN_IP];            /**< Hotspot IPv4 address. Default PD_AP_IP_DEFAULT. */

#ifdef PD_HAS_PRINTER
    pd_printer_settings_t printer;    /**< Printer settings section. Owned by the extension that uses a printer. */
#endif

    bool ha_enabled;                  /**< Connect to the Home Assistant MQTT broker. */
    char ha_host[PD_LEN_BROKER];      /**< Broker host name or IPv4 address. */
    uint16_t ha_port;                 /**< Broker port. Default 1883. */
    char ha_user[PD_LEN_USER];        /**< Broker user name. */
    char ha_pass[PD_LEN_PASS];        /**< Broker password. */
    bool ha_discovery;                /**< Publish HA discovery. Default true. */

#ifdef PD_FAMILY_LIGHT
    pd_light_settings_t light;        /**< Light settings section. Owned by the light extension. */
#elif defined(PD_FAMILY_POWER)
    pwr_settings_t pwr;               /**< Power settings section. Owned by the power extension. */
#elif defined(PD_FAMILY_HEATER)
    breath_settings_t heater;         /**< Heater settings section. Owned by the Breath extension. */
#endif
} pd_settings_t;

/** Change groups reported by settings updates. Modules restart only what changed. */
enum {
    PD_CHG_DEVICE = 1u << 0,   /**< hostname, lang, setup_done. */
    PD_CHG_WIFI = 1u << 1,     /**< Station or hotspot settings. */
    PD_CHG_SOURCE = 1u << 2,   /**< Printer-data source. */
    PD_CHG_PRINTER = 1u << 3,  /**< Printer binding, IP, access code, auto_address. */
    PD_CHG_HA = 1u << 4,       /**< Broker connection or discovery settings. */
    PD_CHG_LIGHT = 1u << 5,    /**< Any light setting. */
    PD_CHG_POWER = 1u << 6,    /**< Any power setting. */
    PD_CHG_HEATER = 1u << 8,   /**< Any heater setting of a Breath product. */
};

#ifdef PD_FAMILY_LIGHT
/** Extension state for the state document: the light status and frame, the printer snapshot, and the sharing status, copied at their old getter positions. */
typedef struct {
    pd_light_status_t status;           /**< Light status copied from the light module. */
    char frame_hex[PD_LED_MAX * 6 + 1]; /**< Hex form of the main LED frame, six characters per LED. */
    pd_printer_snapshot_t printer;      /**< Printer snapshot copied from the printer module. */
    pd_relay_status_t relay;            /**< Sharing status copied from the relay module. */
} pd_ext_state_capture_t;

/** Extension state for the Home Assistant state document, copied at the old getter positions. */
typedef struct {
    pd_light_status_t status;      /**< Light status copied from the light module. */
    pd_printer_snapshot_t printer; /**< Printer snapshot copied from the printer module. */
} pd_ext_ha_capture_t;
#elif defined(PD_FAMILY_HEATER)
/** Extension state for the state document: one coherent applied Breath pass. */
typedef struct {
    uint8_t reserved;              /**< Reserved and zero. */
    breath_snapshot_t snapshot;    /**< Applied state copied from the Breath owner. */
    pd_printer_snapshot_t printer; /**< Printer snapshot of the same owner pass. */
    pd_relay_status_t relay;       /**< Relay status of the same owner pass. */
} pd_ext_state_capture_t;

/** Extension state for the Home Assistant state document: one coherent applied Breath pass. */
typedef struct {
    uint8_t reserved;              /**< Reserved and zero. */
    breath_snapshot_t snapshot;    /**< Applied state copied from the Breath owner. */
    pd_printer_snapshot_t printer; /**< Printer snapshot of the same owner pass. */
    pd_relay_status_t relay;       /**< Relay status of the same owner pass. */
} pd_ext_ha_capture_t;
#else
/** Extension state for the state document: one coherent power snapshot. */
typedef struct {
    pwr_snapshot_t power; /**< Power snapshot copied from the power module. */
} pd_ext_state_capture_t;

/** Extension state for the Home Assistant state document: one coherent power snapshot. */
typedef struct {
    pwr_snapshot_t power; /**< Power snapshot copied from the power module. */
} pd_ext_ha_capture_t;
#endif

/** Event log level. */
typedef enum { PD_LOG_INFO = 0, PD_LOG_WARN, PD_LOG_ERROR } pd_log_level_t;

/** One event log entry for the UI and HA attributes. */
typedef struct {
    uint32_t uptime_s;     /**< Seconds since boot. */
    pd_log_level_t level;  /**< Severity. */
    char msg[96];          /**< Plain-language message. */
} pd_event_t;

/* ------------------------------------------------------------------------------------------
 * Settings (pd_settings.c, owner: core)
 * ---------------------------------------------------------------------------------------- */

/** Loads settings from NVS, or fills defaults when absent or invalid. Call once at boot. */
esp_err_t pd_settings_init(void);
/** Copies the current settings into out under the settings lock. */
void pd_settings_get(pd_settings_t *out);
/** Returns true when the settings store can accept changes and has a writer lock. */
bool pd_settings_ready(void);
/** Returns a counter that increments on every applied settings change. */
uint32_t pd_settings_version(void);
/** Fills s with factory defaults. The MAC-based hotspot SSID is included. */
void pd_settings_defaults(pd_settings_t *s);

/**
 * Validates a partial settings document (docs/API.md "Settings document") and applies it.
 * The whole patch is validated before any change. On success the record is saved, the version
 * increments, pd_settings_changed() is called with the change mask, and *changed_mask is set.
 * On failure nothing changes and err holds a plain-language reason. Empty or absent password
 * fields keep the stored value. persist=false applies without writing flash (HA debounce).
 */
esp_err_t pd_settings_apply_json(const char *json, size_t len, bool persist, uint32_t *changed_mask,
                                 char *err, size_t err_len);
/**
 * Typed change of one settings candidate. It runs under the writer lock on a copy of the current record.
 * It returns false and fills err to refuse the whole write, and then nothing changes. err_len is the size
 * of err and is never zero. A mutator that changes only fixed-width members lets the record be committed
 * without serializing it.
 */
typedef bool (*pd_settings_mutate_fn)(pd_settings_t *cand, void *ctx, char *err, size_t err_len);
/**
 * Applies one typed change in RAM only, without waiting for the writer lock. mutate edits the candidate; ctx is
 * passed to it. A refusal returns ESP_ERR_INVALID_ARG with nothing changed. The mutation must change only
 * fixed-width members (numbers, booleans, enumerations) and must not allocate, because the record is committed
 * without serializing it. A settings write that holds the writer lock makes this return ESP_ERR_TIMEOUT with
 * nothing changed; the caller asks the client to send the change again. On success changed_mask receives the
 * changed groups and the changed hooks run.
 */
esp_err_t pd_settings_try_update(pd_settings_mutate_fn mutate, void *ctx, uint32_t *changed_mask);
/**
 * Applies one typed change to a candidate record under the writer lock, without a JSON document. mutate edits the
 * candidate; ctx is passed to it. A refusal returns ESP_ERR_INVALID_ARG and fills err; the whole write is dropped.
 * err may be NULL, and then the reason is discarded. The change runs the same admission, validation through
 * commit_candidate(), and change notification as an API write. With persist true the record is written before this
 * returns. On success changed_mask receives the changed groups. A power-family caller is the extension itself, so
 * no extension applied hook runs here.
 */
esp_err_t pd_settings_update(pd_settings_mutate_fn mutate, void *ctx, bool persist, uint32_t *changed_mask,
                             char *err, size_t err_len);
#ifdef PD_FAMILY_POWER
/**
 * Saves a Wi-Fi network only when no station SSID is stored. The check and the save run under the writer lock of the
 * settings store, so a concurrent API save is never overwritten. The patch passes the normal validation. It changes
 * only wifi.ssid and wifi.password and never sets setup_done. *applied is true only when the network was saved. A
 * stored network, or a validation failure, leaves the settings unchanged and sets *applied false. Power family only.
 */
esp_err_t pd_settings_apply_wifi_if_unset(const char *ssid, const char *password, bool *applied);
#endif
/**
 * Serializes settings to JSON. With credentials=false, password and access-code fields are
 * omitted and "<field>_set" booleans are written instead. Caller frees the result with free().
 */
char *pd_settings_to_json(bool credentials);
/** Saves the current record when it differs from flash. Used by debounced HA changes. */
esp_err_t pd_settings_flush(void);
/** Erases this firmware's settings namespace only. Stock app_nvs stays untouched. */
esp_err_t pd_settings_factory_reset(void);
#ifdef PD_HAS_PRINTER
/**
 * Saves a new printer IP after an SSDP address change. Applies it only when the source is Bambu,
 * auto_address is on, and the bound serial equals `serial`; else returns ESP_ERR_INVALID_STATE
 * and changes nothing. Writes flash only on change. Light and heater families.
 */
esp_err_t pd_settings_set_printer_ip(const char *serial, const char *ip);
/** Opaque JSON type of the shared printer state serializer below. cJSON.h declares the full type. */
struct cJSON;
/**
 * Appends the shared printer members to node: source, link, phase, progress, fan, remaining_min, layer,
 * total_layers, nozzle, nozzle_target, bed, bed_target, stage (null when unknown), stage_text, error, warning,
 * print_error, job, age_s, full_wait_s, name, model, serial, ip, relay, relay_ip, relay_rssi, and rssi_smooth.
 * Defined in pd_printer_names.c. The light and heater state documents share it, so both report the same shape.
 */
bool pd_printer_state_json(struct cJSON *node, const pd_settings_t *s, const pd_printer_snapshot_t *p,
                           const pd_relay_status_t *r, uint32_t full_wait_s, int64_t now_us);
#endif

/**
 * Called by pd_settings after an applied change. Implemented in pd_app.c. It dispatches to
 * pd_net_apply(), pd_ext_apply_printer(), pd_ha_apply(), and pd_ext_apply() without blocking.
 */
void pd_settings_changed(uint32_t mask);

/* ------------------------------------------------------------------------------------------
 * Shared runtime state and event log (pd_state.c, owner: core)
 * ---------------------------------------------------------------------------------------- */

/** Initializes locks and the event log. Call before any other module starts. */
void pd_state_init(void);
/** Returns a counter that increments whenever state visible to the UI or HA changes. */
uint32_t pd_state_version(void);
/** Increments the state version. Call after any change that the UI or HA should see. */
void pd_state_touch(void);
/** Adds one event to the 32-entry log ring, logs it, and touches the state version. */
void pd_log_event(pd_log_level_t level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/**
 * Copies up to max newest events, oldest first. Returns the count copied. When seq is non-NULL it
 * receives the newest sequence number of the same locked snapshot, or 0 when the log is empty.
 */
size_t pd_log_get(pd_event_t *out, size_t max, uint32_t *seq);
/** Returns the sequence number of the newest event, 0 when the log is empty. */
uint32_t pd_log_seq(void);
/** Clears the event log. */
void pd_log_clear(void);
/** Records user activity from the UI, HA, or button. Wakes the light from standby. */
void pd_activity(void);
/** Returns the esp_timer time in microseconds of the last user activity. */
int64_t pd_activity_time(void);

/* ------------------------------------------------------------------------------------------
 * Network (pd_net.c, owner: core)
 * ---------------------------------------------------------------------------------------- */

/** Network status for the UI and HA. */
typedef struct {
    bool sta_configured;       /**< A station SSID is stored. */
    bool sta_connected;        /**< Station has an IP address. */
    char sta_ip[PD_LEN_IP];    /**< Station IPv4 address, empty when not connected. */
    char ssid[PD_LEN_SSID];    /**< Station SSID. */
    int8_t rssi;               /**< Station RSSI in dBm, 0 when not connected. */
    uint32_t sta_since_s;      /**< Uptime in seconds when the current station link got its IP, 0 when not connected. */
    char sta_error[48];        /**< Last join failure in plain words, empty when none. */
    bool ap_on;                /**< Hotspot is running. */
    char ap_ip[PD_LEN_IP];     /**< Hotspot IPv4 address. */
    char ap_ssid[PD_LEN_SSID]; /**< Hotspot SSID. */
} pd_net_status_t;

/** One Wi-Fi scan result. */
typedef struct {
    char ssid[PD_LEN_SSID]; /**< Network name. */
    int8_t rssi;            /**< Signal in dBm. */
    bool secure;            /**< True when a password is needed. */
} pd_wifi_ap_t;

/** Starts Wi-Fi station and hotspot per settings, the captive DNS while the hotspot runs, and mDNS. */
esp_err_t pd_net_start(void);
/** Applies changed Wi-Fi or device settings without blocking the caller. */
void pd_net_apply(uint32_t mask);
/** Copies the network status. */
void pd_net_status(pd_net_status_t *out);
/** Starts an asynchronous Wi-Fi scan. Results arrive in pd_net_scan_results(). */
esp_err_t pd_net_scan_start(void);
/** Copies up to max scan results sorted by signal. Returns the count. *busy is true while scanning. */
size_t pd_net_scan_results(pd_wifi_ap_t *out, size_t max, bool *busy);
/** Asks for one join attempt with the saved credentials now. Ignored while an attempt runs or the link is up. Returns ESP_ERR_INVALID_STATE when no SSID is saved. */
esp_err_t pd_net_retry(void);
/** Turns the hotspot on until restart, regardless of ap_mode. Used by the 5 s button hold. */
void pd_net_force_ap(void);
/** Returns true when the station has an IP address. */
bool pd_net_sta_up(void);
/**
 * Holds or releases every radio change of the network manager for a firmware upload. A hold waits up to 2 s for a
 * running manager pass. After a hold returns true no join, disconnect, channel change, scan, hotspot change, or
 * settings apply starts until the release; held work stays pending and runs after the release. A hold returns false
 * and holds nothing while a join or a scan runs, or while a pass is still running after the 2 s wait (it can still
 * move the radio); retry a moment later.
 */
bool pd_net_radio_hold(bool hold);
/** Returns the 12-hex-digit lowercase station MAC string used in IDs, for example "188b0eafdaf0". */
const char *pd_net_mac_id(void);

#ifdef PD_FAMILY_POWER
#include "pd_net_policy.h"

/** Channel ownership that the Panda Touch link asks of the network manager. The values match pd_netpol_mode_t. */
typedef enum {
    PD_NET_TOUCH_RELEASE = 0, /**< Remove every Touch constraint. The normal network policy resumes. */
    PD_NET_TOUCH_BIND,        /**< Exclusive binding: no joins or scans, the radio sits on the requested channel. */
} pd_net_touch_mode_t;

/** Request from the Touch link. The manager keeps the latest one and acts on it in its own task. */
typedef struct {
    uint32_t generation;       /**< Request generation, echoed in pd_net_touch_status_t.generation. */
    pd_net_touch_mode_t mode;  /**< Requested channel ownership. */
    uint8_t channel;           /**< Bind channel, or a one-time restoration on release (zero skips it). */
} pd_net_touch_request_t;

/** Phase of the channel manager. */
typedef pd_netpol_phase_t pd_net_touch_phase_t;

/** Failure of the Touch channel manager. */
typedef pd_netpol_err_t pd_net_touch_err_t;

/** Copy of the Touch channel manager state. */
typedef struct {
    uint32_t generation;        /**< Generation of the last request that the manager acted on. */
    bool ready;                 /**< The requested channel state is in place (bind: acknowledged, bound: accepted). */
    pd_net_touch_err_t error;   /**< Channel failure: none, illegal channel, or the driver refused the change. */
    uint8_t channel;            /**< Primary channel of the radio now, 0 when unknown. */
    uint8_t station_channel;    /**< Channel of the associated station, 0 when not associated. */
    bool station_up;            /**< The station has an IP address. Never synthetic. */
    uint8_t legal[PD_NETPOL_CH_MAX]; /**< Legal channels of the country setting, in order. */
    uint8_t legal_count;        /**< Number of valid entries in legal. */
    bool binding;               /**< Exclusive binding is active. */
    pd_net_touch_phase_t phase; /**< Channel manager phase. */
    uint32_t record_generation; /**< Record request whose driver apply completed. */
    bool record_done;           /**< The record request reached a terminal driver result. */
    bool record_ok;             /**< Driver credential/channel application succeeded. */
    uint32_t driver_generation; /**< Wi-Fi driver restarts since start. A change means the ESP-NOW peers must be installed again. */
} pd_net_touch_status_t;

/**
 * Stores the latest Touch request and wakes the network manager. Never blocks on Wi-Fi. On release the idle radio can return
 * to a previous peer channel once. Normal Wi-Fi resumes even if the channel change fails.
 */
void pd_net_touch_request(const pd_net_touch_request_t *request);
/** Copies the Touch channel manager status. Zeroed before the network started. */
void pd_net_touch_status(pd_net_touch_status_t *out);
/**
 * Registers the change callback of the Touch owner. The network manager calls it, outside its lock, after a manager
 * status change, a record completion, and every station connection or address change, so the owner re-reads the
 * status instead of waking on a timer. fn is set once; it never changes and is never cleared.
 */
void pd_net_touch_set_notify(void (*fn)(void));
/**
 * Requests the channel of one accepted stock record through the network owner. The credentials reach the station
 * through the settings store and its fan-out, which this path never repeats. A connected station completes the
 * request without a change. Power family only.
 */
void pd_net_touch_record_apply(uint32_t generation, uint8_t channel);
#endif

/* ------------------------------------------------------------------------------------------
 * Button (pd_button.c, owner: light extension)
 * ---------------------------------------------------------------------------------------- */

#ifdef PD_FAMILY_LIGHT
/** Starts the GPIO9 poller. Short press toggles power. A 5 s hold opens the hotspot. Light family only. */
esp_err_t pd_button_start(void);
#endif

/* ------------------------------------------------------------------------------------------
 * Home Assistant (pd_ha.c, owner: ha)
 * ---------------------------------------------------------------------------------------- */

/** Home Assistant connection status. */
typedef struct {
    bool enabled;       /**< Broker connection is enabled in settings. */
    bool connected;     /**< MQTT session is up. */
    char error[64];     /**< Last failure in plain words, empty when none. */
    char base[48];      /**< Base topic, for example "panda_status/188b0eafdaf0". */
} pd_ha_status_t;

/** Starts the HA MQTT client when enabled. */
esp_err_t pd_ha_start(void);
/** Applies HA setting changes. Non-blocking. */
void pd_ha_apply(uint32_t mask);
/** Copies the HA status. */
void pd_ha_status(pd_ha_status_t *out);
#ifdef PD_FAMILY_POWER
/** Returns the lowest free stack of the HA publisher task in bytes, or 0 while that task does not run. Power family only, for the heap and stack log. */
size_t pd_ha_stack_high_water(void);
#endif

/* ------------------------------------------------------------------------------------------
 * Web server, API, WebSocket, OTA (pd_web.c, owner: web)
 * ---------------------------------------------------------------------------------------- */

/** Starts the HTTP server on port 80 with the UI, API, WebSocket, captive redirects, and OTA. Also starts the liveness check. */
esp_err_t pd_web_start(void);
/**
 * Starts the safe-mode HTTP server on port 80: recovery page, GET /api/info, POST /ota, restart and boot_inactive
 * commands, and captive redirects. It starts no push task and needs no other module except the network.
 * Also starts the liveness check and the 10 minute safe-mode timeout.
 */
esp_err_t pd_web_start_safe(void);
/** Returns true when the HTTP server task ran its liveness check within the last 20 s. */
bool pd_web_alive(void);

/* ------------------------------------------------------------------------------------------
 * Read-only device diagnostics (pd_diag.c, owner: core). Linked only when PD_DIAG is set.
 * ---------------------------------------------------------------------------------------- */

#ifdef PD_HAS_DIAG
/**
 * Builds the diagnostics document: chip, flash size, security state, partition table, boot slots, both otadata
 * entries, and NVS statistics. A field that cannot be read is null with an "<name>_error" string. The document never
 * holds credentials or eFuse key data. Returns a heap string the caller frees, or NULL when out of memory.
 */
char *pd_diag_json(void);
/**
 * Maps a flash region name ("bootloader", "partition_table", "otadata") to its flash offset and size.
 * Returns false for any other name or when the region is not present. Never maps NVS or an app slot.
 */
bool pd_diag_region(const char *name, uint32_t *offset, uint32_t *size);
#endif

/* ------------------------------------------------------------------------------------------
 * System helpers (pd_state.c, owner: core)
 * ---------------------------------------------------------------------------------------- */

/** Claims the only restart slot before an upload, boot switch, reset, or restart. False means busy. */
bool pd_restart_reserve(void);
/** Releases the caller's reservation if preparation fails before the timer starts. */
void pd_restart_cancel(void);
/** Arms the reserved restart after delay_ms. The reservation stays held until reboot. */
void pd_restart_later(uint32_t delay_ms);

/* ------------------------------------------------------------------------------------------
 * Boot guard (pd_bootguard_esp.c, owner: core)
 * ---------------------------------------------------------------------------------------- */

/**
 * Decides safe mode and the slot fallback for this boot, saves an abnormal reset, and restarts after a switch.
 * Call once after NVS init.
 */
void pd_bootguard_start(void);
/** Returns true when this boot runs in safe mode. Valid after pd_bootguard_start(). */
bool pd_bootguard_safe_mode(void);
/** Returns the safe-mode reason text, or an empty string in normal mode. Valid after pd_bootguard_start(). */
const char *pd_bootguard_safe_reason(void);
/** Records a web server hang in retained memory, so the next boot counts the restart as a crash. Call just before esp_restart(). */
void pd_bootguard_mark_hang(void);
/** Replays the saved boot history and the current restart reason in the event log. Call after pd_state_init(). */
void pd_bootguard_log(void);
/** Arms the one-shot healthy timer that clears the crash count, but not safe mode, 60 s after startup. Call at the end of pd_start(). */
void pd_bootguard_arm(void);
