/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Printer types and printer module contracts: the printer source, phase, and link enums, the printer settings
 * section, the printer snapshot, discovery results, the sharing status, the name tables, and the printer data
 * functions.
 *
 * Light or heater family. pd.h includes this header after its length constants, so it needs PD_LEN_NAME and its
 * siblings from pd.h and is not standalone. Owner: shared printer module. The heater build uses the same parser,
 * transport, and relay; its settings accept only the Bambu or None source.
 */
#pragma once

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "esp_err.h"

#if !defined(PD_FAMILY_LIGHT) && !defined(PD_FAMILY_HEATER)
#error "pd_printer.h belongs to the light or heater family build"
#endif
/** Length of one resolved AMS or external-spool material string, including the terminating zero (contract 5.2). */
#define PD_MATERIAL_LEN 24

/* ------------------------------------------------------------------------------------------
 * Shared printer value types
 * ---------------------------------------------------------------------------------------- */

/** Selected source. Bambu and Home Assistant are printer sources and update the printer snapshot. DDP is not a printer source. */
typedef enum {
    PD_SRC_NONE = 0,  /**< No printer. The bar shows the manual light. */
    PD_SRC_BAMBU = 1, /**< Direct Bambu LAN MQTT connection. Default. */
    PD_SRC_HA = 2,    /**< Snapshots published by a Home Assistant automation. */
    PD_SRC_DDP = 3,   /**< DDP receiver. A DDP sender streams colors to the bar. No printer link. */
} pd_source_t;

/** Normalized printer phase. Seven values, listed below. */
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

/** Kind of the active spool (system contract 5.2). */
typedef enum {
    PD_TRAY_NONE = 0, /**< No active tray, or the material is not confirmed. */
    PD_TRAY_AMS,      /**< An AMS unit and slot. */
    PD_TRAY_EXT       /**< The external spool, print.vt_tray. */
} pd_tray_kind_t;

/** Presence state of one heater-critical printer field (system contract 5.2). */
typedef enum {
    PD_FIELD_FRESH = 0,   /**< Present and within its age bound. */
    PD_FIELD_STALE,       /**< Present, but older than its bound. */
    PD_FIELD_MISSING,     /**< Absent from the report. */
    PD_FIELD_UNCONFIRMED  /**< Present, but not confirmed for the current session. */
} pd_field_state_t;

/** One heater-critical printer field with its presence and age. */
typedef struct {
    pd_field_state_t state; /**< Presence state. */
    uint32_t age_s;         /**< Age in seconds, 0 when not present. */
} pd_printer_field_t;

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
    uint32_t warning_attr;   /**< HMS attr word of the first identified warning. Meaningful only with warning_code_valid. */
    uint32_t warning_code;   /**< HMS code word of the same entry. Meaningful only with warning_code_valid. */
    bool warning_code_valid; /**< True when the two words identify a live warning. A warning can exist without them. */
    uint32_t print_error;    /**< Raw print_error, 0 when none. */
    char job[64];            /**< Job or file name, empty when unknown. */
    uint32_t job_gen;        /**< Increments on each new job. Lets the light reset its hold. */
    int64_t last_report_us;  /**< esp_timer time of the last valid report, 0 when none. */
    int64_t bed_received_us; /**< Local receipt of the last confirmed bed measurement, 0 when unknown. */
    uint32_t bed_lag_s;      /**< Age at receipt, including the relay's report lag, 0 when direct. */
    pd_tray_kind_t tray_kind; /**< Active spool kind. */
    int16_t tray_ams;        /**< AMS unit id, -1 when not an AMS tray. */
    int16_t tray_slot;       /**< Tray id inside the AMS unit, -1 when not an AMS tray. */
    char material[PD_MATERIAL_LEN]; /**< Resolved active material string, empty when unknown. */
    bool external_spool;     /**< True when the active spool is the external one. */
    bool chamber_valid;      /**< True when chamber_c holds the printer-reported value. */
    float chamber_c;         /**< Optional printer chamber temperature, for comparison only. */
    pd_printer_field_t phase_field; /**< Phase presence and age. */
    pd_printer_field_t bed_field;   /**< Bed temperature presence and age. */
    pd_printer_field_t tray_field;  /**< Active tray presence and age. */
    pd_printer_field_t material_field; /**< Material presence and age. */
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
    bool rev_valid;          /**< True when the peer reported a protocol revision. */
    uint8_t rev;             /**< Peer relay protocol revision. A following heater needs 4 or later for material data. */
} pd_relay_status_t;

/* ------------------------------------------------------------------------------------------
 * Name tables (implemented in pd_printer_names.c). Wire names used in JSON and HA.
 * ---------------------------------------------------------------------------------------- */

/** Wire names of the sources, indexed by pd_source_t. Shared with the settings codec. */
extern const char *const pd_source_names[];

/** Maps a phase wire name to a phase. Returns false for an unknown name. */
bool pd_phase_from_name(const char *s, pd_phase_t *out);

/** Resets a snapshot to "nothing known": unknown phase, -1 integers, and NaN floats. */
static inline void pd_printer_snapshot_unknown(pd_printer_snapshot_t *s)
{
    /* Every numeric field starts unknown; the caller sets the source and link. */
    memset(s, 0, sizeof(*s));
    s->phase = PD_PHASE_UNKNOWN;
    s->progress = -1;
    s->fan = -1;
    s->remaining_min = -1;
    s->layer = -1;
    s->total_layers = -1;
    s->nozzle = NAN;
    s->nozzle_target = NAN;
    s->bed = NAN;
    s->bed_target = NAN;
    s->stage = -1;
    s->tray_ams = -1;
    s->tray_slot = -1;
    s->chamber_c = NAN;
    s->phase_field.state = PD_FIELD_MISSING;
    s->bed_field.state = PD_FIELD_MISSING;
    s->tray_field.state = PD_FIELD_MISSING;
    s->material_field.state = PD_FIELD_MISSING;
}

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


