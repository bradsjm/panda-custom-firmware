/**
 * Pure thermostat of the Breath heater. Slice A freeze: the placeholder requests no heat and reports no foldback,
 * so integration stays cold until Slice C lands.
 * Owner: Breath product, Slice C. Contract: system contract 2.5 and 10.2.
 */
#include "breath_thermostat.h"

void breath_thermostat_init(breath_thermostat_state_t *state, breath_thermostat_out_t *out)
{
    if (state != NULL) {
        *state = (breath_thermostat_state_t){0};
    }
    if (out != NULL) {
        *out = (breath_thermostat_out_t){0};
    }
}

void breath_thermostat_step(breath_thermostat_state_t *state, int16_t target_c, bool demand_heat,
                            const breath_sensor_view_t *chamber, const breath_sensor_view_t *element,
                            uint64_t now_us, breath_thermostat_out_t *out)
{
    (void)target_c;
    (void)demand_heat;
    (void)chamber;
    (void)element;
    (void)now_us;
    if (state != NULL) {
        state->heat_on = false;
    }
    if (out != NULL) {
        *out = (breath_thermostat_out_t){0};
        out->heat_request = false;
        out->foldback = false;
    }
}
