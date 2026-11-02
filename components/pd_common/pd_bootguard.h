/**
 * Pure boot-loop guard state machine and boot-history helper, buildable without ESP-IDF.
 * Owner: core. Contract: pd.h "Boot guard". The ESP glue lives in pd_bootguard_esp.c.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Consecutive crash resets on one slot that trigger a fallback to the other slot. */
#define PD_GUARD_MAX_FAILS 3
/** Entries kept in the saved boot history; a new entry drops the oldest one. */
#define PD_GUARD_HISTORY 5
/** Value of pd_guard_t.magic that marks the RTC guard state as valid. */
#define PD_GUARD_MAGIC 0x50424731u

/** Reset kind of the guard and of one saved boot-history entry. */
typedef enum {
    PD_RST_NORMAL = 0, /**< Software restart, external reset, or deep-sleep wake. */
    PD_RST_POWER_ON,   /**< Power-on reset. */
    PD_RST_PANIC,      /**< Panic handler reset. */
    PD_RST_INT_WDT,    /**< Interrupt watchdog reset. */
    PD_RST_TASK_WDT,   /**< Task watchdog reset. */
    PD_RST_OTHER_WDT,  /**< Any other watchdog reset. */
    PD_RST_BROWNOUT,   /**< Brownout reset. */
    PD_RST_SWITCHED,   /**< Pseudo kind: the guard switched to the other slot. */
} pd_reset_t;

/** Action that pd_guard_step() asks the glue code to take on this boot. */
typedef enum {
    PD_GUARD_RUN = 0, /**< Keep running the current slot. */
    PD_GUARD_SWITCH,  /**< Switch the boot slot to the other app. */
} pd_guard_action_t;

/** Guard state kept across resets in RTC memory. */
typedef struct {
    uint32_t magic;    /**< PD_GUARD_MAGIC when the other fields are valid. */
    uint8_t fails;     /**< Consecutive crash resets on the running slot. */
    uint8_t fell_back; /**< 1 when a fallback to the other slot already happened. */
} pd_guard_t;

/** One saved abnormal reset or slot switch. */
typedef struct {
    uint8_t kind;     /**< pd_reset_t value of the reset, or PD_RST_SWITCHED. */
    uint8_t slot;     /**< Slot that was running: 0 for app0, 1 for app1. */
    char version[22]; /**< Version of the app that was running, NUL-terminated. */
} pd_boot_entry_t;

/** Returns true for panic, interrupt watchdog, task watchdog, and other watchdog resets. */
bool pd_reset_is_crash(pd_reset_t r);
/** Returns the plain-language name of a reset kind, for the event log. */
const char *pd_reset_name(pd_reset_t r);
/**
 * Applies one reset to the guard state and returns the action for this boot.
 * An invalid magic or a power-on reset starts from a clean state.
 */
pd_guard_action_t pd_guard_step(pd_guard_t *g, pd_reset_t r);
/** Marks the startup as healthy: clears the crash count and the fallback mark. Call after 60 s. */
void pd_guard_healthy(pd_guard_t *g);
/**
 * Appends e to list, which holds count entries of at most max, and drops the oldest entry when full.
 * Returns the new count. A count above max is clamped to max.
 */
size_t pd_boot_push(pd_boot_entry_t *list, size_t count, size_t max, const pd_boot_entry_t *e);
