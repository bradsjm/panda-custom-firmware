/**
 * Pure safety layer of the Breath heater. Slice A freeze: every pass keeps the inhibit not_ready and refuses heat.
 * Owner: Breath product, Slice C. Contract: system contract 3 and 10.2.
 */
#include "breath_safety.h"

void breath_safety_init(breath_safety_state_t *state, breath_safety_out_t *out)
{
    if (state != NULL) {
        *state = (breath_safety_state_t){0};
        state->fault = BREATH_FAULT_CODE_NONE;
        state->inhibit = BREATH_INHIBIT_CODE_NOT_READY;
    }
    if (out != NULL) {
        *out = (breath_safety_out_t){0};
        out->inhibit = true;
        out->inhibit_code = BREATH_INHIBIT_CODE_NOT_READY;
        out->heat_allowed = false;
        out->fault = BREATH_FAULT_CODE_NONE;
    }
}

void breath_safety_step(breath_safety_state_t *state, const breath_sensor_view_t *chamber,
                        const breath_sensor_view_t *element, const breath_printer_view_t *printer,
                        bool heater_commanded, bool blower_commanded, uint64_t now_us, breath_safety_out_t *out)
{
    (void)chamber;
    (void)element;
    (void)printer;
    (void)heater_commanded;
    (void)blower_commanded;
    (void)now_us;
    breath_safety_init(state, out);
}

bool breath_safety_clear_ready(const breath_safety_state_t *state, const breath_sensor_view_t *chamber,
                               const breath_sensor_view_t *element, uint64_t now_us)
{
    (void)state;
    (void)chamber;
    (void)element;
    (void)now_us;
    return false;
}

void breath_safety_clear(breath_safety_state_t *state)
{
    if (state != NULL) {
        state->latched = false;
        state->fault = BREATH_FAULT_CODE_NONE;
    }
}
