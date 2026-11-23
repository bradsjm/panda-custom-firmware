/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Selected product extension interface. The core calls these functions at fixed points. This build links
 * exactly one implementation: the light extension (pd_light_*.c) in a light build, the power extension
 * (products/pwr/main) in a power build, or the heater extension (products/breath/main) in a heater build.
 * The interface holds ordinary functions, not callbacks or tables.
 * Owner: core. The light extension implements it in pd_light_ext.c, pd_light_settings.c, pd_light_web.c, and
 * pd_light_ha.c. The power and heater extensions implement it in the product main component.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "pd.h"

/** Opaque HTTP request type, the same type that esp_http_server.h declares. */
typedef struct httpd_req httpd_req_t;
/** Opaque URI handler type, the same type that esp_http_server.h declares. */
typedef struct httpd_uri httpd_uri_t;

/** Settings change bits that belong to the extension. Factory reset reports them with the core bits. */
#ifdef PD_FAMILY_LIGHT
#define PD_EXT_SETTINGS_CHANGE_MASK (PD_CHG_SOURCE | PD_CHG_PRINTER | PD_CHG_LIGHT)
#elif defined(PD_FAMILY_POWER)
#define PD_EXT_SETTINGS_CHANGE_MASK (PD_CHG_POWER | PD_CHG_TOUCH)
#else
#define PD_EXT_SETTINGS_CHANGE_MASK (PD_CHG_SOURCE | PD_CHG_PRINTER | PD_CHG_HEATER)
#endif

/** Result of one extension API command: the outcome, the HTTP status class, and the error text. */
typedef struct {
    bool ok;        /**< True when the command succeeded or is pending. */
    unsigned status; /**< HTTP status: 200 done, 202 pending, or 400, 404, 409, 503 for a failure. Light uses 200 and 400 only. */
    char error[96]; /**< Plain-language reason of a failure, empty on success. */
} pd_ext_command_result_t;

/** Startup stages in which the core asks the extension to start its modules. */
typedef enum {
    PD_EXT_START_EARLY,         /**< Before the network starts. */
    PD_EXT_START_NETWORK_READY, /**< After the network start attempt, whether or not it succeeded, and before Home Assistant. */
    PD_EXT_START_LATE,  /**< After the web server starts. */
    PD_EXT_START_SAFE   /**< In safe mode, between the network and the safe web server. */
} pd_ext_start_stage_t;

/** Positions in the settings document at which the extension adds its members. */
typedef enum {
    PD_EXT_SETTINGS_BEFORE_HA, /**< The source and printer members, after the wifi section and before the ha section. */
    PD_EXT_SETTINGS_AFTER_HA   /**< The light section, after the ha section. */
} pd_ext_settings_stage_t;

/** Parts of the /api/info document that the extension adds. */
typedef enum {
    PD_EXT_INFO_FEATURES, /**< Members of the "features" object, before the core diagnostics member. */
    PD_EXT_INFO_FIELDS,   /**< Members of the document root. */
    PD_EXT_INFO_FAMILY    /**< The "light", "power", and "touch" members of the "features" object, after the core diagnostics member. */
} pd_ext_info_stage_t;

/** Parts of the Home Assistant discovery components that the extension adds. */
typedef enum {
    PD_EXT_HA_COMPONENTS_LIGHT,    /**< The components of the primary family (light or power), before the printer components. */
    PD_EXT_HA_COMPONENTS_PRINTER,  /**< The printer components, between the light components and the restart button. */
    PD_EXT_HA_COMPONENTS_IDENTIFY  /**< The identify button, after the restart button. */
} pd_ext_ha_components_stage_t;

/** Parts of the inbound topic list that the extension supplies. */
typedef enum {
    PD_EXT_HA_TOPICS_BEFORE_RESTART, /**< The topics that the core subscribes to before the restart topic. */
    PD_EXT_HA_TOPICS_AFTER_RESTART   /**< The topics that the core subscribes to after the restart topic. */
} pd_ext_ha_topics_stage_t;

/** Starts the extension modules of one startup stage. Logs a failed start and continues. */
void pd_ext_start(pd_ext_start_stage_t stage);
/** Routes the source and printer bits of a settings change mask to the printer module without blocking. Runs before the Home Assistant apply. */
void pd_ext_apply_printer(uint32_t mask);
/** Routes a settings change mask to the extension modules without blocking. */
void pd_ext_apply(uint32_t mask);
/** Sets the extension settings of s to factory defaults. */
void pd_ext_settings_defaults(pd_settings_t *s);
/** Applies the extension part of one stage of a settings patch. Returns false and fills err when a field is invalid. Both stages receive the same before snapshot. */
bool pd_ext_settings_patch(pd_ext_settings_stage_t stage, pd_settings_t *s, const pd_settings_t *before,
                           const cJSON *root, bool load, char *err, size_t err_len);
/** Appends the extension settings members of one stage to the settings document. Returns false on allocation failure. */
bool pd_ext_settings_json(pd_ext_settings_stage_t stage, cJSON *root, const pd_settings_t *s, bool credentials);
/** Returns the settings change bits in which the extension settings of a and b differ. */
uint32_t pd_ext_settings_diff(const pd_settings_t *a, const pd_settings_t *b);
/** One row of the settings change-group table: one change bit and its wire name. */
typedef struct {
    uint32_t mask;    /**< Change bit of pd.h. */
    const char *name; /**< Group name of the API response. */
} pd_ext_change_group_t;
/**
 * Returns the complete ordered change-group table of the family and writes its row count to *count. The table names
 * every bit that a settings response or the serial log can report, in the documented order.
 */
const pd_ext_change_group_t *pd_ext_change_groups(size_t *count);
/** Fixes extension settings that the rules refuse, as the load path needs. Returns true when s changed. */
bool pd_ext_settings_migrate(pd_settings_t *s);
/** Resets the extension settings of s to defaults, as the lighting reset needs. */
void pd_ext_settings_reset(pd_settings_t *s);
/**
 * Applies a new printer IP to a settings candidate, as the SSDP address follower needs. Returns
 * ESP_ERR_INVALID_ARG for a NULL or invalid argument and ESP_ERR_INVALID_STATE when the binding does not
 * match. Sets *changed to true only after it changed the candidate. It is pure and calls no other module.
 */
esp_err_t pd_ext_settings_printer_ip(pd_settings_t *candidate, const char *serial, const char *ip,
                                     bool *changed);

/** Copies the extension status for the state document, at the position of the old status getter. */
void pd_ext_state_status_capture(pd_ext_state_capture_t *out);
/** Copies the main extension frame for the state document, at the position of the old frame getter. */
void pd_ext_state_frame_capture(pd_ext_state_capture_t *out);
/** Copies the printer snapshot for the state document, at the position of the old printer getter. */
void pd_ext_state_printer_capture(pd_ext_state_capture_t *out);
/** Copies the sharing status for the state document, at the position of the old sharing getter. */
void pd_ext_state_relay_capture(pd_ext_state_capture_t *out);
/** Appends the printer object to the state document before the extension members. Returns false on a fatal allocation failure. */
bool pd_ext_state_printer_json(cJSON *root, const pd_settings_t *settings, pd_ext_state_capture_t *capture,
                               int64_t now_us);
/** Appends the extension members to the state document. settings is the same record that the core captured for this document. Returns false on a fatal allocation failure. */
bool pd_ext_state_json(cJSON *root, const pd_settings_t *settings, pd_ext_state_capture_t *capture);
/** Appends the extension members of one stage to the /api/info document. */
void pd_ext_info_json(pd_ext_info_stage_t stage, cJSON *object);
/**
 * Runs one extension API command. Returns true when the name is recognized, even when the command failed. The core
 * sets *result to success (ok true, status 200, empty error) before the call. A recognized command that fails sets
 * ok false, a status, and an error text.
 */
bool pd_ext_command(const char *name, const cJSON *root, pd_ext_command_result_t *result);
#ifdef PD_FAMILY_LIGHT
/** Serves the extension audio route. Light family only. */
esp_err_t pd_ext_audio(httpd_req_t *req);
#endif

/** Copies the printer snapshot for the Home Assistant state document, at the position of the old printer getter. */
void pd_ext_ha_printer_capture(pd_ext_ha_capture_t *out);
/** Copies the extension status for the Home Assistant state document. */
void pd_ext_ha_capture(pd_ext_ha_capture_t *out, const pd_settings_t *settings);
/** Appends the extension members to the Home Assistant state document. Returns false on allocation failure. */
bool pd_ext_ha_state_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture);
/** Appends the printer object to the Home Assistant state document. last_event is the newest event text that the core copied. Returns false on allocation failure. */
bool pd_ext_ha_printer_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture,
                            const char *last_event);
/** Builds the Home Assistant logo state document, or returns NULL when the product has no logo or on failure. The core calls it in the light family only. */
char *pd_ext_ha_logo_state(void);
/** Adds the extension discovery components of one stage. Returns false on allocation failure. */
bool pd_ext_ha_components(pd_ext_ha_components_stage_t stage, cJSON *components, const pd_settings_t *settings,
                          bool removal_stubs);
/** Runs one Home Assistant command by topic suffix. Returns true when the suffix is recognized. */
bool pd_ext_ha_command(const char *suffix, const char *payload, size_t len);
/**
 * Runs one Home Assistant input topic by suffix, before the core rejects a retained message. Returns true when the
 * suffix is an input topic of the extension, also for a retained or invalid message.
 */
bool pd_ext_ha_input(const char *suffix, const char *payload, size_t len, bool retained);
/** Tells the extension that the MQTT client is connected or disconnected. Runs in the MQTT event context and in the publisher task. */
void pd_ext_ha_up(bool up);
/** Publishes the extension availability topic when its state changed, or always when force is true. Runs in the publisher task. */
void pd_ext_ha_availability(bool force);
/** Forgets the last published availability, so the next call publishes again. Runs in the publisher task. */
void pd_ext_ha_reset(void);
/**
 * Returns the extension topic suffix at an index of one stage, an empty string for a slot that this product does not
 * have, or NULL after the last slot of the stage.
 */
const char *pd_ext_ha_topic(pd_ext_ha_topics_stage_t stage, size_t index);
/**
 * Tells the extension that an OTA upload starts or ends. On the power family the start call is a handshake: it closes
 * output-setting admission, pauses the owner, checkpoints its records, and returns after the owner acknowledged or a
 * bounded wait ended. A failed checkpoint is logged and does not stop the upload. The light family only notes the mode.
 * The heater family shuts its outputs down for the restart: the start call forces the heater and blower off.
 */
void pd_ext_ota(bool active);
/** Runs the extension action of a short button press. */
void pd_ext_button_short(void);
/**
 * Returns the extension HTTP routes of this family, or NULL with *count 0 when it has none. The core registers them
 * after its own routes and before the tail routes, so a specific extension route wins over the API fallback.
 */
const httpd_uri_t *pd_ext_web_routes(size_t *count);
/**
 * Returns the extension settings intent of one parsed settings document, before the document is freed. The power
 * family uses bit 0 for a pwr.countdown_s JSON number; the other families return 0.
 */
uint32_t pd_ext_settings_intent(const cJSON *root);
/**
 * Reports the committed settings record after a successful write. intent is the value that pd_ext_settings_intent()
 * returned for the same document, so an explicit write of an unchanged value still reports.
 */
void pd_ext_settings_applied(uint32_t intent, const pd_settings_t *after);

#ifdef PD_FAMILY_HEATER
/** Serves GET /api/heater/history. Heater family only. */
esp_err_t pd_ext_heater_history(httpd_req_t *req);
/** Serves GET /api/heater/faults. Heater family only. */
esp_err_t pd_ext_heater_faults(httpd_req_t *req);
/**
 * Answers one legacy `/ws` client frame. Returns a newly allocated reply document, or NULL when the frame is not a
 * stock root. *legacy is set true when the socket must switch to the legacy format (amendment L1).
 */
char *pd_ext_legacy_ws_request(const char *payload, size_t len, bool *legacy);
/** Returns the snapshot that a legacy socket receives on connect, or NULL when unavailable. */
char *pd_ext_legacy_ws_hello(void);
/** Returns the 1 Hz legacy settings push, or NULL when unavailable. */
char *pd_ext_legacy_ws_push(void);
#endif

/**
 * Runs in the Home Assistant publisher task before the retained device discovery document is built and published. The
 * heater family uses it to retire the per-entity discovery topics of earlier firmware.
 */
void pd_ext_ha_discovery_before(void);
/**
 * Runs in the publisher task after the discovery publish attempt. published is the result of the final document. The
 * heater family completes its migration here.
 */
void pd_ext_ha_discovery_after(bool published);

#ifdef PD_FAMILY_POWER
/**
 * Settings admission of the power family, step one. The settings store calls it with its writer lock held after it
 * validated a candidate and before it writes anything. cur is the current record, which the writer lock keeps stable,
 * and cand is the candidate. It refuses a candidate that changes an output setting while an OTA upload runs: it returns ESP_ERR_NOT_ALLOWED and fills
 * err. On success it holds one permission token that excludes the OTA start until pd_ext_settings_release(). It never
 * waits for the power owner task, so it cannot deadlock with the owner's own settings writes.
 */
esp_err_t pd_ext_settings_admit(const pd_settings_t *cur, const pd_settings_t *cand, char *err, size_t err_len);
/** Settings admission of the power family, step two: releases the token that pd_ext_settings_admit() took. Call it after the commit, also after a failed commit. */
void pd_ext_settings_release(void);
/** Serves POST /cmd: one raw AA frame from the Panda Touch HTTP fallback. Replies text "pwr_ok" or "pwr_failed" with status 200. Power family only. */
esp_err_t pd_ext_touch_cmd(httpd_req_t *req);
/** Serves GET /get_power: the 67-byte Panda Touch status frame as application/octet-stream. Power family only. */
esp_err_t pd_ext_touch_get_power(httpd_req_t *req);
/** Serves GET /update_ele_data: the stock power JSON that monitoring tools poll. Power family only. */
esp_err_t pd_ext_update_ele_data(httpd_req_t *req);
/**
 * Serves GET /api/power/history: the last 60 one-second active power readings as
 * {"interval_s":1,"power_w":[...]}, oldest first, where null is a second without a fresh reading. Power family only.
 */
esp_err_t pd_ext_power_history(httpd_req_t *req);
#endif
