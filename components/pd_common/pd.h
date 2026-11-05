/**
 * Shared contracts for the Panda Status replacement firmware.
 *
 * Every module includes this header. Each module owns one .c file and implements only the
 * functions listed under its section. Cross-module calls use only these functions.
 * Design reference: docs/DESIGN.md. Wire contract: docs/API.md.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "pd_light.h"

/* ------------------------------------------------------------------------------------------
 * Build identity and fixed hardware
 * ---------------------------------------------------------------------------------------- */

/** Product identity and hardware values. One constant instance lives in each product's app_main.c. */
typedef struct {
    const char *name;             /**< Display name: boot log, /api/info "product", mDNS instance, HA device name. */
    const char *model;            /**< HA device model. */
    const char *stock_project;    /**< ESP-IDF project name of the stock firmware; marks the inactive slot as stock. */
    const char *hostname_default; /**< Factory hostname. */
    const char *ap_ssid_prefix;   /**< Factory hotspot SSID prefix; four MAC hex digits follow. */
    const char *ha_id;            /**< HA prefix of the base topic, discovery topic, device id, and unique ids. */
    const char *ha_origin_name;   /**< HA discovery origin name. */
    const char *ha_origin_url;    /**< HA discovery origin URL. */
    int led_gpio;                 /**< WS2812 data GPIO. */
    int button_gpio;              /**< BOOT button GPIO, active low with internal pull-up. */
    uint8_t led_count_default;    /**< Factory LED count, 1..PD_LED_MAX. */
    uint32_t fx_mask;             /**< Effects the main string offers in every profile, one PD_FX_BIT() per effect. */
    bool ring;                    /**< True when the main string is a closed ring. The UI draws it as a circle. */
    bool audio;                   /**< True when the product has the microphone: music mode, music settings, audio API. */
    const pd_logo_hw_t *logo;     /**< Logo string, NULL when the product has none. */
    int fan_gpio;                 /**< Part-cooling fan PWM input for the fan speed, -1 to use the printer report. */
    bool diagnostics;             /**< True to serve the read-only GET /api/diagnostics routes. */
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

/** Selected source. Bambu and Home Assistant are printer sources and update the printer snapshot. DDP is not a printer source. */
typedef enum {
    PD_SRC_NONE = 0,  /**< No printer. The bar shows the manual light. */
    PD_SRC_BAMBU = 1, /**< Direct Bambu LAN MQTT connection. Default. */
    PD_SRC_HA = 2,    /**< Snapshots published by a Home Assistant automation. */
    PD_SRC_DDP = 3,   /**< DDP receiver. A DDP sender streams colors to the bar. No printer link. */
} pd_source_t;

/** Normalized printer phase. Seven values, see DESIGN.md section 5. */
typedef enum {
    PD_PHASE_UNKNOWN = 0,
    PD_PHASE_IDLE,
    PD_PHASE_PREPARING,
    PD_PHASE_PRINTING,
    PD_PHASE_PAUSED,
    PD_PHASE_FINISHED,
    PD_PHASE_FAILED,
} pd_phase_t;

/** Printer-data link status for the selected source. */
typedef enum {
    PD_LINK_OFF = 0,      /**< Source is None, or no printer is bound. */
    PD_LINK_CONNECTING,   /**< Connecting to the data source. */
    PD_LINK_LIVE,         /**< A valid report arrived less than 60 s ago. */
    PD_LINK_STALE,        /**< Connected, but no valid report for 60 s. */
    PD_LINK_OFFLINE,      /**< Printer unreachable or the HA snapshot says offline. */
    PD_LINK_AUTH_FAILED,  /**< The printer rejected the access code. */
    PD_LINK_WAITING,      /**< Connected to the data source, waiting for the first valid report. */
} pd_link_t;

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

/** Printer settings section: the selected source and the bound printer. The source is a root member of the settings document. */
typedef struct {
    pd_source_t source;               /**< Selected source: a printer source, none, or ddp. Default Bambu. */
    char pr_name[PD_LEN_NAME];        /**< Bound printer display name. */
    char pr_serial[PD_LEN_SERIAL];    /**< Bound printer serial. Empty means not bound. */
    char pr_ip[PD_LEN_IP];            /**< Bound printer IPv4 address. */
    char pr_code[PD_LEN_CODE];        /**< Printer LAN access code. */
    char pr_model[PD_LEN_MODEL];      /**< Model code from SSDP, for display only. */
    bool auto_address;                /**< Follow SSDP address changes. Default true. */
} pd_printer_settings_t;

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

    pd_printer_settings_t printer;    /**< Printer settings section. Owned by the extension that uses a printer. */

    bool ha_enabled;                  /**< Connect to the Home Assistant MQTT broker. */
    char ha_host[PD_LEN_BROKER];      /**< Broker host name or IPv4 address. */
    uint16_t ha_port;                 /**< Broker port. Default 1883. */
    char ha_user[PD_LEN_USER];        /**< Broker user name. */
    char ha_pass[PD_LEN_PASS];        /**< Broker password. */
    bool ha_discovery;                /**< Publish HA discovery. Default true. */

    pd_light_settings_t light;        /**< Light settings section. Owned by the light extension. */
} pd_settings_t;

/** Change groups reported by settings updates. Modules restart only what changed. */
enum {
    PD_CHG_DEVICE = 1u << 0,   /**< hostname, lang, setup_done. */
    PD_CHG_WIFI = 1u << 1,     /**< Station or hotspot settings. */
    PD_CHG_SOURCE = 1u << 2,   /**< Printer-data source. */
    PD_CHG_PRINTER = 1u << 3,  /**< Printer binding, IP, access code, auto_address. */
    PD_CHG_HA = 1u << 4,       /**< Broker connection or discovery settings. */
    PD_CHG_LIGHT = 1u << 5,    /**< Any light setting. */
};

/** Printer snapshot. Unknown numeric values use -1 (integers) or NAN (floats). */
typedef struct {
    pd_source_t source;      /**< Source that produced this snapshot. */
    pd_link_t link;          /**< Link status. */
    pd_phase_t phase;        /**< Normalized phase. */
    int8_t progress;         /**< 0..100, or -1. */
    int8_t fan;              /**< Part-cooling fan 0..100 percent, or -1. */
    int32_t remaining_min;   /**< Minutes left, or -1. */
    int32_t layer;           /**< Current layer, or -1. */
    int32_t total_layers;    /**< Total layers, or -1. */
    float nozzle;            /**< Nozzle temperature in deg C, or NAN. */
    float nozzle_target;     /**< Nozzle target, or NAN. */
    float bed;               /**< Bed temperature, or NAN. */
    float bed_target;        /**< Bed target, or NAN. */
    int16_t stage;           /**< Raw stg_cur, or -1. 0 and 255 mean no special activity. */
    bool error;              /**< Live error: print_error nonzero or HMS fatal/serious. */
    bool warning;            /**< Live warning: HMS common or unknown severity. */
    uint32_t print_error;    /**< Raw print_error, 0 when none. */
    char job[64];            /**< Job or file name, empty when unknown. */
    uint32_t job_gen;        /**< Increments on each new job. Lets the light reset its hold. */
    int64_t last_report_us;  /**< esp_timer time of the last valid report, 0 when none. */
} pd_printer_snapshot_t;

/** One discovered printer from an SSDP scan. */
typedef struct {
    char serial[PD_LEN_SERIAL]; /**< From USN. */
    char ip[PD_LEN_IP];         /**< From Location. */
    char model[PD_LEN_MODEL];   /**< From DevModel.bambu.com. */
    char name[PD_LEN_NAME];     /**< From DevName.bambu.com. */
} pd_found_printer_t;

/** Printer-data sharing role of this device for its bound printer. Order is the wire order of the state document. */
typedef enum {
    PD_RELAY_OFF = 0, /**< No printer is bound, the station is down, or the sharing socket is not open. */
    PD_RELAY_LISTEN,  /**< Waiting out the listen time before it claims the connection. */
    PD_RELAY_CLAIM,   /**< Claiming the connection, waiting for other devices to stand back. */
    PD_RELAY_DIRECT,  /**< Holds the printer connection and sends the snapshot. */
    PD_RELAY_FOLLOW,  /**< Applies the snapshot of another Panda device and does not connect. */
} pd_relay_role_t;

/** Sharing status for the UI. */
typedef struct {
    pd_relay_role_t role;    /**< Role of this device for its bound printer. */
    char peer_ip[PD_LEN_IP]; /**< Panda device whose data this device applies, empty when none. */
    int8_t self_rssi;        /**< Smoothed station RSSI of this device in dBm, -128 when unknown. */
    int8_t peer_rssi;        /**< RSSI of the followed relay in dBm as it reported it, -128 when unknown or none. */
} pd_relay_status_t;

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

/** Event log level. */
typedef enum { PD_LOG_INFO = 0, PD_LOG_WARN, PD_LOG_ERROR } pd_log_level_t;

/** One event log entry for the UI and HA attributes. */
typedef struct {
    uint32_t uptime_s;     /**< Seconds since boot. */
    pd_log_level_t level;  /**< Severity. */
    char msg[96];          /**< Plain-language message. */
} pd_event_t;

/* ------------------------------------------------------------------------------------------
 * Name tables (implemented in pd_printer_names.c). Wire names used in JSON and HA.
 * ---------------------------------------------------------------------------------------- */

/** Returns the wire name of a phase, for example "paused". */
const char *pd_phase_name(pd_phase_t p);
/** Parses a phase wire name. Returns false for an unknown name. */
bool pd_phase_parse(const char *name, pd_phase_t *out);
/** Returns the wire name of a link status, for example "auth_failed". */
const char *pd_link_name(pd_link_t l);
/** Returns the wire name of a sharing role, for example "follow". */
const char *pd_relay_role_name(pd_relay_role_t r);
/** Returns the wire name of a source: "none", "bambu", "ha", or "ddp". */
const char *pd_source_name(pd_source_t s);
/** Returns a human-readable stage text for stg_cur, or "Stage N" when unknown. Writes into buf. */
const char *pd_stage_text(int16_t stage, char *buf, size_t len);

/* ------------------------------------------------------------------------------------------
 * Settings (pd_settings.c, owner: core)
 * ---------------------------------------------------------------------------------------- */

/** Loads settings from NVS, or fills defaults when absent or invalid. Call once at boot. */
esp_err_t pd_settings_init(void);
/** Copies the current settings into out under the settings lock. */
void pd_settings_get(pd_settings_t *out);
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
 * Serializes settings to JSON. With credentials=false, password and access-code fields are
 * omitted and "<field>_set" booleans are written instead. Caller frees the result with free().
 */
char *pd_settings_to_json(bool credentials);
/** Saves the current record when it differs from flash. Used by debounced HA changes. */
esp_err_t pd_settings_flush(void);
/** Erases this firmware's settings namespace only. Stock app_nvs stays untouched. */
esp_err_t pd_settings_factory_reset(void);
/**
 * Saves a new printer IP after an SSDP address change. Applies it only when the source is Bambu,
 * auto_address is on, and the bound serial equals `serial`; else returns ESP_ERR_INVALID_STATE
 * and changes nothing. Writes flash only on change.
 */
esp_err_t pd_settings_set_printer_ip(const char *serial, const char *ip);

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
/** Copies up to max newest events, oldest first. Returns the count copied. */
size_t pd_log_get(pd_event_t *out, size_t max);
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
/** Returns the 12-hex-digit lowercase station MAC string used in IDs, for example "188b0eafdaf0". */
const char *pd_net_mac_id(void);

/* ------------------------------------------------------------------------------------------
 * Button (pd_button.c, owner: core)
 * ---------------------------------------------------------------------------------------- */

/** Starts the GPIO9 poller. Short press toggles power. A 5 s hold opens the hotspot. */
esp_err_t pd_button_start(void);

/* ------------------------------------------------------------------------------------------
 * Printer data (pd_printer.c, pd_bambu.c, pd_bambu_parse.c, pd_ssdp.c, owner: printer)
 * ---------------------------------------------------------------------------------------- */

/** Starts the selected source and the SSDP address follower. */
esp_err_t pd_printer_start(void);
/** Applies source or printer setting changes. Non-blocking. */
void pd_printer_apply(uint32_t mask);
/** Copies the snapshot. The link field already reflects the 60 s stale rule. */
void pd_printer_get(pd_printer_snapshot_t *out);
/** Requests a full report from the printer, subject to the 5 min minimum interval. */
esp_err_t pd_printer_request_full(void);
/** Seconds until another full report may be requested, 0 when allowed now. */
uint32_t pd_printer_full_wait_s(void);
/**
 * Applies one Home Assistant snapshot (docs/API.md "HA printer input"). Called by pd_ha.
 * Ignored unless the source is HA. Returns ESP_ERR_INVALID_ARG for an invalid document.
 */
esp_err_t pd_printer_ha_input(const char *json, size_t len);
/**
 * Marks the HA MQTT client as connected or disconnected.
 * When the source is HA, a CONNECTING or WAITING link becomes WAITING while the client is up and
 * CONNECTING when it is down. Ignored when the source is not HA.
 */
void pd_printer_ha_up(bool up);
/** Starts a 6 s SSDP discovery scan. Results arrive in pd_printer_scan_results(). */
esp_err_t pd_printer_scan_start(void);
/** Copies up to max discovered printers. Returns the count. *busy is true while scanning. */
size_t pd_printer_scan_results(pd_found_printer_t *out, size_t max, bool *busy);

/** Copies the sharing status (pd_relay.c). peer_ip is the Panda device whose data this device applies, empty when none. */
void pd_relay_status(pd_relay_status_t *out);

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
/** Returns true while an OTA upload runs. Other modules may pause heavy work. */
bool pd_web_ota_active(void);
/** Returns true when the HTTP server task ran its liveness check within the last 20 s. */
bool pd_web_alive(void);

/* ------------------------------------------------------------------------------------------
 * Read-only device diagnostics (pd_diag.c, owner: core)
 * ---------------------------------------------------------------------------------------- */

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

/* ------------------------------------------------------------------------------------------
 * System helpers (pd_state.c, owner: core)
 * ---------------------------------------------------------------------------------------- */

/** Restarts the chip after delay_ms, so an HTTP response can finish first. */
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
/** Records a web server hang in RTC memory, so the next boot counts the restart as a crash. Call just before esp_restart(). */
void pd_bootguard_mark_hang(void);
/** Replays the saved boot history and the current restart reason in the event log. Call after pd_state_init(). */
void pd_bootguard_log(void);
/** Arms the one-shot healthy timer that clears the crash count, but not safe mode, 60 s after startup. Call at the end of pd_start(). */
void pd_bootguard_arm(void);
