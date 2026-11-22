/**
 * Pure mode policy of the Breath heater. Slice A freeze: this file holds the frozen enum wire names and a safe
 * placeholder policy that requests no demand. Slice C replaces the placeholder with the full state machine.
 * Owner: Breath product, Slice C. Contract: system contract 2 and 10.2.
 */
#include <stddef.h>

#include "breath_policy.h"

/** Frozen wire names of breath_op_state_t, in enum order. */
static const char *const k_op_names[BREATH_OP_COUNT] = {
    "off", "auto_wait", "filter", "prerun", "heating", "hold", "purge", "cooldown", "fault", "update",
};

/** Frozen wire names of breath_op_reason_t, in enum order. */
static const char *const k_reason_names[BREATH_REASON_COUNT] = {
    "none", "user", "update_failed", "no_printer", "link", "reconnect", "idle", "bed_low", "rearm", "cap",
    "below_heat", "material_off", "material_unknown", "old_relay", "unconfirmed", "job_lock", "target_zero",
    "prerun", "rising", "at_target", "foldback", "pause", "stale", "error", "unbound", "dry_ready", "dry_done",
    "purge", "cooldown", "update",
};

/** Frozen wire names of breath_inhibit_code_t, in enum order. */
static const char *const k_inhibit_names[BREATH_INHIBIT_CODE_COUNT] = {
    "none", "not_ready", "sensor", "strap", "timer", "watchdog", "foldback", "prerun", "link", "stale",
    "reconnect", "pause", "error", "rearm", "cap", "dry_done", "update", "reboot", "material_off",
    "material_unknown", "old_relay", "unconfirmed", "job_lock", "target_zero", "no_printer",
};

/** Frozen wire names of breath_fault_code_t, in enum order. */
static const char *const k_fault_names[BREATH_FAULT_COUNT] = {
    "none", "cutoff", "overtemp", "sensor_open", "sensor_short", "sensor_adc", "stale", "lease", "driver",
    "failed_heater", "not_warming", "welded", "latch_unreadable", "owner",
};

/** Frozen wire names of breath_led_state_t, in enum order. */
static const char *const k_led_names[BREATH_LED_STATE_COUNT] = {"off", "on", "blink1", "blink2"};

/** Frozen wire names of breath_target_source_t, in enum order. */
static const char *const k_target_names[] = {"none", "shared", "class", "dry"};

/** Frozen wire names of breath_material_class_t, in enum order. */
static const char *const k_class_names[BREATH_MATERIAL_CLASS_COUNT] = {
    "pla", "petg", "tpu", "abs", "asa", "pc", "pa", "other",
};

/** Frozen wire names of breath_dry_preset_t, in enum order. */
static const char *const k_dry_names[] = {"pla", "petg", "custom"};

/** Frozen wire names of breath_material_meta_t, in enum order. */
static const char *const k_meta_names[] = {"ok", "missing", "unknown", "none", "unconfirmed", "old_relay"};

/** Frozen wire names of breath_field_state_t, in enum order. */
static const char *const k_field_names[] = {"fresh", "stale", "missing", "unconfirmed"};

const char *breath_op_name(breath_op_state_t op)
{
    return (op >= 0 && op < BREATH_OP_COUNT) ? k_op_names[op] : "unknown";
}

const char *breath_reason_name(breath_op_reason_t reason)
{
    return (reason >= 0 && reason < BREATH_REASON_COUNT) ? k_reason_names[reason] : "none";
}

const char *breath_inhibit_name(breath_inhibit_code_t inhibit)
{
    return (inhibit > BREATH_INHIBIT_CODE_NONE && inhibit < BREATH_INHIBIT_CODE_COUNT) ? k_inhibit_names[inhibit]
                                                                                      : NULL;
}

const char *breath_fault_name(breath_fault_code_t fault)
{
    return (fault > BREATH_FAULT_CODE_NONE && fault < BREATH_FAULT_COUNT) ? k_fault_names[fault] : NULL;
}

const char *breath_led_name(breath_led_state_t led)
{
    return (led >= 0 && led < BREATH_LED_STATE_COUNT) ? k_led_names[led] : "off";
}

const char *breath_target_source_name(breath_target_source_t source)
{
    return ((size_t)source < sizeof(k_target_names) / sizeof(k_target_names[0])) ? k_target_names[source] : "none";
}

const char *breath_class_name(breath_material_class_t cls)
{
    return (cls >= 0 && cls < BREATH_MATERIAL_CLASS_COUNT) ? k_class_names[cls] : "other";
}

const char *breath_dry_preset_name(breath_dry_preset_t preset)
{
    return ((size_t)preset < sizeof(k_dry_names) / sizeof(k_dry_names[0])) ? k_dry_names[preset] : "pla";
}

const char *breath_meta_name(breath_material_meta_t meta)
{
    return ((size_t)meta < sizeof(k_meta_names) / sizeof(k_meta_names[0])) ? k_meta_names[meta] : "unknown";
}

const char *breath_field_state_name(breath_field_state_t state)
{
    return ((size_t)state < sizeof(k_field_names) / sizeof(k_field_names[0])) ? k_field_names[state] : "missing";
}

void breath_policy_init(breath_policy_state_t *state, breath_policy_out_t *out)
{
    if (state != NULL) {
        *state = (breath_policy_state_t){0};
    }
    if (out != NULL) {
        *out = (breath_policy_out_t){0};
        out->demand = BREATH_DEMAND_NONE;
        out->src = BREATH_TARGET_NONE;
        out->op = BREATH_OP_AUTO_WAIT;
        out->reason = BREATH_REASON_NATIVE_NONE;
    }
}

breath_op_state_t breath_policy_step(const breath_settings_t *settings, const breath_printer_view_t *printer,
                                     const breath_sensor_view_t *chamber, breath_mode_t mode, bool enabled,
                                     uint64_t now_us, breath_policy_state_t *state, breath_policy_out_t *out)
{
    (void)settings;
    (void)printer;
    (void)chamber;
    (void)mode;
    (void)enabled;
    (void)now_us;
    if (state != NULL) {
        state->session_active = false;
        state->purge_running = false;
        state->dry_running = false;
    }
    breath_policy_init(NULL, out);
    return BREATH_OP_AUTO_WAIT;
}

void breath_policy_rearm(breath_policy_state_t *state)
{
    if (state != NULL) {
        state->job_error_block = false;
        state->job_rearmed = true;
    }
}
