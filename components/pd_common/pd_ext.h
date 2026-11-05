/**
 * Selected product extension interface. The core calls these functions at fixed points. This build links
 * exactly one implementation, the light extension (pd_light_*.c). The interface holds ordinary functions,
 * not callbacks or tables.
 * Owner: core. Implemented by the light extension in pd_light_ext.c, pd_light_settings.c, pd_light_web.c, and
 * pd_light_ha.c.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "pd.h"

/** Opaque HTTP request type, the same type that esp_http_server.h declares. */
typedef struct httpd_req httpd_req_t;

/** Settings change bits that belong to the extension. Factory reset reports them with the core bits. */
#define PD_EXT_SETTINGS_CHANGE_MASK PD_CHG_LIGHT

/** Startup stages in which the core asks the extension to start its modules. */
typedef enum {
    PD_EXT_START_EARLY, /**< Before the network starts. */
    PD_EXT_START_LATE,  /**< After the web server starts. */
    PD_EXT_START_SAFE   /**< In safe mode, between the network and the safe web server. */
} pd_ext_start_stage_t;

/** Parts of the /api/info document that the extension adds. */
typedef enum {
    PD_EXT_INFO_FEATURES, /**< Members of the "features" object. */
    PD_EXT_INFO_FIELDS    /**< Members of the document root. */
} pd_ext_info_stage_t;

/** Parts of the Home Assistant discovery components that the extension adds. */
typedef enum {
    PD_EXT_HA_COMPONENTS_LIGHT,    /**< The light components, before the printer components. */
    PD_EXT_HA_COMPONENTS_IDENTIFY  /**< The identify button, after the restart button. */
} pd_ext_ha_components_stage_t;

/** Starts the extension modules of one startup stage. Logs a failed start and continues. */
void pd_ext_start(pd_ext_start_stage_t stage);
/** Routes a settings change mask to the extension modules without blocking. */
void pd_ext_apply(uint32_t mask);
/** Sets the extension settings of s to factory defaults. */
void pd_ext_settings_defaults(pd_settings_t *s);
/** Applies the extension part of a settings patch. Returns false and fills err when a field is invalid. */
bool pd_ext_settings_patch(pd_settings_t *s, const pd_settings_t *before, const cJSON *root, bool load,
                           char *err, size_t err_len);
/** Appends the extension settings members to the settings document. Returns false on allocation failure. */
bool pd_ext_settings_json(cJSON *root, const pd_settings_t *s);
/** Returns the settings change bits in which the extension settings of a and b differ. */
uint32_t pd_ext_settings_diff(const pd_settings_t *a, const pd_settings_t *b);
/** Fixes extension settings that the rules refuse, as the load path needs. Returns true when s changed. */
bool pd_ext_settings_migrate(pd_settings_t *s);
/** Resets the extension settings of s to defaults, as the lighting reset needs. */
void pd_ext_settings_reset(pd_settings_t *s);

/** Copies the extension status for the state document, at the position of the old status getter. */
void pd_ext_state_status_capture(pd_ext_state_capture_t *out);
/** Copies the main extension frame for the state document, at the position of the old frame getter. */
void pd_ext_state_frame_capture(pd_ext_state_capture_t *out);
/** Appends the extension members to the state document. Reuses capture->frame_hex as scratch. Returns false on a fatal allocation failure. */
bool pd_ext_state_json(cJSON *root, pd_ext_state_capture_t *capture);
/** Appends the extension members of one stage to the /api/info document. */
void pd_ext_info_json(pd_ext_info_stage_t stage, cJSON *object);
/** Runs one extension API command. Returns true when the name is recognized, even when the command failed. */
bool pd_ext_command(const char *name, const cJSON *root, bool *ok, char *message, size_t message_size);
/** Serves the extension audio route. */
esp_err_t pd_ext_audio(httpd_req_t *req);

/** Copies the extension status for the Home Assistant state document. */
void pd_ext_ha_capture(pd_ext_ha_capture_t *out, const pd_settings_t *settings);
/** Appends the extension members to the Home Assistant state document. Returns false on allocation failure. */
bool pd_ext_ha_state_json(cJSON *root, const pd_settings_t *settings, const pd_ext_ha_capture_t *capture);
/** Builds the Home Assistant logo state document, or returns NULL when the product has no logo or on failure. */
char *pd_ext_ha_logo_state(void);
/** Adds the extension discovery components of one stage. Returns false on allocation failure. */
bool pd_ext_ha_components(pd_ext_ha_components_stage_t stage, cJSON *components, const pd_settings_t *settings,
                          bool removal_stubs);
/** Runs one Home Assistant command by topic suffix. Returns true when the suffix is recognized. */
bool pd_ext_ha_command(const char *suffix, const char *payload, size_t len);
/** Returns the extension topic suffix at an index, or NULL when the product has none there. */
const char *pd_ext_ha_topic(size_t index);
/** Tells the extension that an OTA upload starts or ends. */
void pd_ext_ota(bool active);
/** Runs the extension action of a short button press. */
void pd_ext_button_short(void);
