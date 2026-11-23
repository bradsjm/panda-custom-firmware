/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure boot-loop guard state machine and boot-history helper, buildable without ESP-IDF.
 * Owner: core. Contract: pd.h "Boot guard". The ESP glue lives in pd_bootguard_esp.c.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Consecutive crash or hang resets that escalate: to safe mode on a normal boot, to a slot switch in safe mode. */
#define PD_GUARD_MAX_FAILS 3
/** Entries kept in the saved boot history; a new entry drops the oldest one. */
#define PD_GUARD_HISTORY 5
/** Value of pd_guard_t.magic that marks the retained guard state as valid. */
#define PD_GUARD_MAGIC 0x50424732u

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
    PD_RST_HANG,       /**< Restart that the web server liveness check requested after a hang. */
} pd_reset_t;

/** Action that pd_guard_step() asks the glue code to take on this boot. */
typedef enum {
    PD_GUARD_RUN = 0, /**< Keep running the current slot in normal mode. */
    PD_GUARD_SWITCH,  /**< Switch the boot slot to the other app. A failed switch stays in safe mode. */
    PD_GUARD_SAFE,    /**< Boot into safe mode on the current slot. Returned on every safe-mode boot. */
} pd_guard_action_t;

/** Guard state kept across resets in retained memory (RTC memory, or .noinit RAM on a chip without it). */
typedef struct {
    uint32_t magic;    /**< PD_GUARD_MAGIC when the other fields are valid. */
    uint8_t fails;     /**< Consecutive crash or hang resets since the last escalation or clean reset. */
    uint8_t fell_back; /**< 1 when a fallback to the other slot already happened. */
    uint8_t safe;      /**< 1 while the firmware boots into safe mode. */
    uint8_t recent_n;  /**< Number of valid entries in recent[]. */
    uint8_t recent[PD_GUARD_MAX_FAILS]; /**< pd_reset_t of the last crash or hang resets, oldest first. */
} pd_guard_t;

/** One saved abnormal reset or slot switch. */
typedef struct {
    uint8_t kind;     /**< pd_reset_t value of the reset, or PD_RST_SWITCHED. */
    uint8_t slot;     /**< Slot that was running: 0 for app0, 1 for app1. */
    char version[22]; /**< Version of the app that was running, NUL-terminated. */
} pd_boot_entry_t;

/** Returns true for panic, interrupt watchdog, task watchdog, other watchdog, and hang resets. */
bool pd_reset_is_crash(pd_reset_t r);
/** Returns the plain-language name of a reset kind, for the event log. */
const char *pd_reset_name(pd_reset_t r);
/**
 * Applies one reset to the guard state and returns the action for this boot.
 * A normal boot that sees 3 crash or hang resets in a row returns PD_GUARD_SAFE and clears the count.
 * In safe mode, 3 more such resets return PD_GUARD_SWITCH, once until a healthy run or a power-on reset.
 * Every boot that stays in safe mode returns PD_GUARD_SAFE or PD_GUARD_SWITCH and keeps g->safe set.
 * A non-crash reset clears the count and safe mode. An invalid magic or a power-on reset starts clean.
 * When record is non-NULL, this function sets *record before it changes any state, so the caller can
 * save the boot history after the step: true for a crash or hang reset that is not a power-on or normal
 * reset, and not when a valid guard already fell back, because a crash loop no slot can fix must not
 * wear the flash. Garbage that looks like a fallback mark is not a valid guard and is still recorded.
 */
pd_guard_action_t pd_guard_step(pd_guard_t *g, pd_reset_t r, bool *record);
/** Marks the startup as healthy: clears the crash count and the fallback mark, but keeps safe mode. Call after 60 s. */
void pd_guard_healthy(pd_guard_t *g);
/**
 * Writes the safe-mode reason into buf, for example "repeated crashes: panic, hang, task watchdog".
 * The text names the last crash or hang resets, oldest first. Returns the text length without the NUL.
 * A cap of zero writes nothing; a short buffer truncates the text.
 */
size_t pd_guard_reason(const pd_guard_t *g, char *buf, size_t cap);
/**
 * Appends e to list, which holds count entries of at most max, and drops the oldest entry when full.
 * Returns the new count. A count above max is clamped to max.
 */
size_t pd_boot_push(pd_boot_entry_t *list, size_t count, size_t max, const pd_boot_entry_t *e);
