/**
 * Home Assistant state, commands, and discovery of the Breath heater. Slice A freeze: no publisher and no
 * subscription. The shared core transport stays the only MQTT client; Slice G replaces this placeholder.
 * Owner: Breath product, Slice G. Contract: system contract 6.4 and 9.
 */
#include <stdio.h>

#include "esp_err.h"
#include "esp_http_server.h"

#include "cJSON.h"

#include "pd_ext.h"

#include "breath_types.h"

/** Starts the heater Home Assistant integration. Returns ESP_ERR_NOT_SUPPORTED until Slice G lands. */
esp_err_t breath_ha_start(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

/** Largest printer list that the heater scan route returns. */
#define BREATH_HA_SCAN_MAX 8

/**
 * Serves GET /api/printers for the heater build: the printers found by the shared discovery scan. Slice A returns an
 * empty list; Slice B fills the fields from the shared SSDP result.
 */
esp_err_t pd_ext_printers(httpd_req_t *req)
{
    char body[96]; /* Static response body. */
    if (req == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(body, sizeof(body), "{\"printers\":[],\"busy\":false}");
    return httpd_resp_sendstr(req, body);
}
