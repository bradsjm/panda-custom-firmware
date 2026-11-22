/**
 * Pure panel logic of the Breath heater. Slice A freeze: no debounce, no gesture, and a zero LED mask, so no output
 * changes until Slice C lands.
 * Owner: Breath product, Slice C. Contract: system contract 4, amendments U2 and U16, and 10.2.
 */
#include "breath_panel_logic.h"

void breath_panel_init(breath_panel_state_t *state, breath_panel_out_t *out)
{
    if (state != NULL) {
        *state = (breath_panel_state_t){0};
    }
    if (out != NULL) {
        *out = (breath_panel_out_t){0};
        out->led_mask = 0;
        for (uint8_t i = 0; i < BREATH_KEY_COUNT; i++) {
            out->leds[i] = BREATH_LED_OFF;
        }
    }
}

void breath_panel_step(breath_panel_state_t *state, const breath_panel_input_t *in, breath_mode_t mode,
                       bool enabled, uint64_t now_us, breath_panel_out_t *out)
{
    (void)state;
    (void)in;
    (void)mode;
    (void)enabled;
    (void)now_us;
    breath_panel_init(NULL, out);
}
