/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests of pd_bootguard.c: crash and hang counting, safe mode, the slot switch, and the saved boot history.
 * Owner: core. Contract: pd_bootguard.h.
 *
 * Contract: three crash or hang resets in a row enter safe mode; three more in safe mode switch the app slot once;
 * a healthy run or a power-on reset re-arms the switch; a software restart leaves safe mode; brownout and normal
 * resets never count; an invalid magic starts clean; the record output asks for a history entry on every abnormal
 * reset except one hidden by a valid fallback mark; the history keeps the newest entries; the guard keeps the newest
 * reset kinds, oldest first, and the reason formatter returns the text length and terminates a short buffer.
 * Defect that makes the tests fail: an inverted counter, safe mode that never switches, a second switch, a software
 * restart that keeps safe mode, a reset that keeps the fallback mark, an overwritten guard magic, a record flag that
 * trusts a fallback mark in garbage, a crash kind that does not count, a recent list that drops the newest kind, or a
 * formatter that overruns its buffer. A test that steps the guard only once cannot see any of them.
 * Why no stronger test exists: pd_guard_step is the whole decision, and it runs on the host without RTC memory or a
 * partition table. The firmware boot path cannot run here, so the literal reset sequences are the strongest check;
 * test/host/ota covers image selection only.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pd_bootguard.h"

static int g_checks, g_failed;

#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// Returns a guard with a valid magic and the given counts, in normal mode.
static pd_guard_t mk_guard(uint8_t fails, uint8_t fell_back)
{
    pd_guard_t g;

    memset(&g, 0, sizeof(g));
    g.magic = PD_GUARD_MAGIC;
    g.fails = fails;
    g.fell_back = fell_back;
    return g;
}

// Returns a guard that is already in safe mode with the given counts.
static pd_guard_t mk_safe(uint8_t fails, uint8_t fell_back)
{
    pd_guard_t g = mk_guard(fails, fell_back);

    g.safe = 1;
    return g;
}

// Applies n crash resets of the given kind and returns the last action.
static pd_guard_action_t crashes(pd_guard_t *g, pd_reset_t kind, int n)
{
    pd_guard_action_t a = PD_GUARD_RUN;
    int i;

    for (i = 0; i < n; i++) {
        a = pd_guard_step(g, kind, NULL);
    }
    return a;
}

// (a) Three crash resets in a row on a normal boot give RUN, RUN, SAFE and clear the count.
static void test_normal_to_safe(void)
{
    pd_guard_t g = mk_guard(0, 0);

    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_RUN);
    CHECK(g.fails == 1);
    CHECK(g.safe == 0);
    CHECK(pd_guard_step(&g, PD_RST_INT_WDT, NULL) == PD_GUARD_RUN);
    CHECK(g.fails == 2);
    CHECK(g.safe == 0);
    CHECK(pd_guard_step(&g, PD_RST_TASK_WDT, NULL) == PD_GUARD_SAFE);
    CHECK(g.fails == 0);
    CHECK(g.safe == 1);
    CHECK(g.fell_back == 0);
    CHECK(g.magic == PD_GUARD_MAGIC);
}

// (b) Hang and crash resets count together, including the catch-all watchdog kind; every mix of three reaches safe
// mode. Defect that this reaches and no other case does: an "other watchdog" reset that does not count, which leaves a
// unit that resets on it in normal mode forever.
static void test_mixed_crash_and_hang(void)
{
    pd_guard_t g = mk_guard(0, 0);

    CHECK(pd_guard_step(&g, PD_RST_HANG, NULL) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_RUN);
    CHECK(g.fails == 2);
    CHECK(pd_guard_step(&g, PD_RST_HANG, NULL) == PD_GUARD_SAFE);
    CHECK(g.safe == 1);

    g = mk_guard(0, 0);
    CHECK(crashes(&g, PD_RST_HANG, 3) == PD_GUARD_SAFE);

    // The catch-all watchdog reset is a crash kind: three of them reach safe mode.
    g = mk_guard(0, 0);
    CHECK(pd_guard_step(&g, PD_RST_OTHER_WDT, NULL) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_OTHER_WDT, NULL) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_OTHER_WDT, NULL) == PD_GUARD_SAFE);
    CHECK(g.safe == 1 && g.fails == 0);

    // A non-crash reset between a hang and a crash restarts the count.
    g = mk_guard(0, 0);
    CHECK(pd_guard_step(&g, PD_RST_HANG, NULL) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_NORMAL, NULL) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_HANG, NULL) == PD_GUARD_RUN);
    CHECK(g.fails == 2);
    CHECK(g.safe == 0);
}

// (c) In safe mode, every boot returns SAFE, and 3 more crash or hang resets return SWITCH.
static void test_safe_to_switch(void)
{
    pd_guard_t g = mk_guard(0, 0);

    CHECK(crashes(&g, PD_RST_PANIC, 3) == PD_GUARD_SAFE);
    CHECK(pd_guard_step(&g, PD_RST_HANG, NULL) == PD_GUARD_SAFE);
    CHECK(g.fails == 1);
    CHECK(g.safe == 1);
    CHECK(pd_guard_step(&g, PD_RST_TASK_WDT, NULL) == PD_GUARD_SAFE);
    CHECK(g.fails == 2);
    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_SWITCH);
    CHECK(g.fails == 0);
    CHECK(g.fell_back == 1);
    CHECK(g.safe == 1);  // A switch that cannot happen leaves the boot in safe mode.
    CHECK(g.magic == PD_GUARD_MAGIC);

    // The restart of the switch itself is a software restart and leaves safe mode.
    CHECK(pd_guard_step(&g, PD_RST_NORMAL, NULL) == PD_GUARD_RUN);
    CHECK(g.safe == 0);
    CHECK(g.fell_back == 1);
}

// (d) The switch happens once: later crashes stay in safe mode until a healthy run or a power-on reset.
static void test_switch_once(void)
{
    pd_guard_t g = mk_safe(0, 1);

    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_SAFE);
    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_SAFE);
    CHECK(pd_guard_step(&g, PD_RST_HANG, NULL) == PD_GUARD_SAFE);
    CHECK(g.fails == 0);
    CHECK(g.fell_back == 1);
    CHECK(g.safe == 1);
    CHECK(crashes(&g, PD_RST_PANIC, 30) == PD_GUARD_SAFE);

    // A healthy run allows one more switch, and safe mode stays.
    pd_guard_healthy(&g);
    CHECK(g.safe == 1);
    CHECK(g.fell_back == 0);
    CHECK(crashes(&g, PD_RST_PANIC, 2) == PD_GUARD_SAFE);
    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_SWITCH);
    CHECK(crashes(&g, PD_RST_PANIC, 3) == PD_GUARD_SAFE);

    // A power-on reset also allows a later fallback, from normal mode through safe mode.
    g = mk_guard(0, 1);
    CHECK(pd_guard_step(&g, PD_RST_POWER_ON, NULL) == PD_GUARD_RUN);
    CHECK(g.fell_back == 0);
    CHECK(crashes(&g, PD_RST_PANIC, 3) == PD_GUARD_SAFE);
    CHECK(crashes(&g, PD_RST_PANIC, 3) == PD_GUARD_SWITCH);

    // With a fallback mark set, a normal boot still goes to safe mode but never switches again.
    g = mk_guard(0, 1);
    CHECK(crashes(&g, PD_RST_PANIC, 3) == PD_GUARD_SAFE);
    CHECK(crashes(&g, PD_RST_PANIC, 3) == PD_GUARD_SAFE);
    CHECK(g.fell_back == 1);
}

// (e) A software restart leaves safe mode and clears the count, whatever the state.
static void test_software_restart(void)
{
    pd_guard_t g = mk_guard(0, 0);

    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_NORMAL, NULL) == PD_GUARD_RUN);
    CHECK(g.fails == 0);
    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_RUN);
    CHECK(g.fails == 1);

    // Safe mode ends with a software restart, and the next crashes start again from zero.
    g = mk_safe(2, 0);
    CHECK(pd_guard_step(&g, PD_RST_NORMAL, NULL) == PD_GUARD_RUN);
    CHECK(g.safe == 0);
    CHECK(g.fails == 0);
    CHECK(crashes(&g, PD_RST_PANIC, 2) == PD_GUARD_RUN);
    CHECK(g.safe == 0);
    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_SAFE);
}

// (f) Brownout and normal resets never count; both clear safe mode and the count.
static void test_non_crash_resets(void)
{
    pd_guard_t g = mk_guard(0, 0);
    unsigned i;

    for (i = 0; i < 100; i++) {
        CHECK(pd_guard_step(&g, PD_RST_BROWNOUT, NULL) == PD_GUARD_RUN);
        CHECK(g.fails == 0);
        CHECK(pd_guard_step(&g, PD_RST_NORMAL, NULL) == PD_GUARD_RUN);
        CHECK(g.fails == 0);
        CHECK(g.fell_back == 0);
        CHECK(g.safe == 0);
    }
    g = mk_guard(0, 1);
    CHECK(pd_guard_step(&g, PD_RST_BROWNOUT, NULL) == PD_GUARD_RUN);
    CHECK(g.fell_back == 1);

    g = mk_safe(1, 0);
    CHECK(pd_guard_step(&g, PD_RST_BROWNOUT, NULL) == PD_GUARD_RUN);
    CHECK(g.safe == 0);
    CHECK(g.fails == 0);
}

// (g) A power-on reset clears the count, safe mode, the fallback mark, and the recent list.
static void test_power_on(void)
{
    pd_guard_t g = mk_safe(2, 1);

    g.recent_n = 2;
    CHECK(pd_guard_step(&g, PD_RST_POWER_ON, NULL) == PD_GUARD_RUN);
    CHECK(g.fails == 0);
    CHECK(g.fell_back == 0);
    CHECK(g.safe == 0);
    CHECK(g.recent_n == 0);
    CHECK(g.magic == PD_GUARD_MAGIC);
}

// (h) A healthy run clears the count and the fallback mark, but not safe mode.
static void test_healthy_keeps_safe(void)
{
    pd_guard_t g = mk_safe(2, 1);

    pd_guard_healthy(&g);
    CHECK(g.fails == 0);
    CHECK(g.fell_back == 0);
    CHECK(g.safe == 1);

    // Normal mode: a healthy run between crashes restarts the count.
    g = mk_guard(2, 0);
    pd_guard_healthy(&g);
    CHECK(g.fails == 0);
    CHECK(g.safe == 0);
    CHECK(crashes(&g, PD_RST_PANIC, 2) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_SAFE);

    // In safe mode, a healthy run then 2 crashes do not switch; the third does.
    g = mk_safe(0, 0);
    CHECK(crashes(&g, PD_RST_HANG, 2) == PD_GUARD_SAFE);
    pd_guard_healthy(&g);
    CHECK(crashes(&g, PD_RST_HANG, 2) == PD_GUARD_SAFE);
    CHECK(g.safe == 1);
    CHECK(pd_guard_step(&g, PD_RST_HANG, NULL) == PD_GUARD_SWITCH);
}

// (i) An invalid magic starts clean; the reset that reveals it does not count.
static void test_invalid_magic(void)
{
    pd_guard_t g;

    memset(&g, 0xAB, sizeof(g));  // Garbage from fresh RTC memory.
    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_RUN);
    CHECK(g.magic == PD_GUARD_MAGIC);
    CHECK(g.fails == 0);
    CHECK(g.fell_back == 0);
    CHECK(g.safe == 0);
    CHECK(g.recent_n == 0);
    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_RUN);
    CHECK(g.fails == 1);
}

// (k) The record output names the abnormal resets to save, and a fallback mark hides one only when the magic is valid.
// Garbage that looks like a fallback mark must not hide a brownout, so the boot history keeps the reset.
static void test_record_flag(void)
{
    pd_guard_t g;
    bool record;

    // Garbage guard with a stray fallback mark: the brownout is still saved.
    memset(&g, 0, sizeof(g));
    g.magic = 0;
    g.fell_back = 1;
    record = false;
    CHECK(pd_guard_step(&g, PD_RST_BROWNOUT, &record) == PD_GUARD_RUN);
    CHECK(record);

    // A valid guard that already fell back does not save more, so the flash is not worn.
    g = mk_safe(0, 1);
    record = true;
    CHECK(pd_guard_step(&g, PD_RST_PANIC, &record) == PD_GUARD_SAFE);
    CHECK(!record);

    // A power-on reset starts clean and is never saved, even with a stray fallback mark.
    g = mk_safe(2, 1);
    record = true;
    CHECK(pd_guard_step(&g, PD_RST_POWER_ON, &record) == PD_GUARD_RUN);
    CHECK(!record);

    // A normal guard saves every crash or hang reset, and a normal reset is never saved.
    g = mk_guard(0, 0);
    record = false;
    CHECK(pd_guard_step(&g, PD_RST_PANIC, &record) == PD_GUARD_RUN);
    CHECK(record);
    record = true;
    CHECK(pd_guard_step(&g, PD_RST_NORMAL, &record) == PD_GUARD_RUN);
    CHECK(!record);
    record = false;
    CHECK(pd_guard_step(&g, PD_RST_HANG, &record) == PD_GUARD_RUN);
    CHECK(record);

    // A NULL record pointer is accepted.
    g = mk_guard(0, 0);
    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_RUN);
}

// (j) The guard keeps the last crash and hang kinds, oldest first, and the reason formatter returns the text length,
// terminates its buffer, and never writes past the capacity. The text itself is display copy, so it is not asserted:
// the truncation case derives its capacity from the returned full text, so a copy edit cannot fail it.
static void test_reason(void)
{
    pd_guard_t g = mk_guard(0, 0);
    pd_guard_t fresh = mk_guard(0, 0); /* Guard that never saw a crash. */
    char buf[96];                      /* Reason after the third crash. */
    char fresh_buf[96];                /* Reason of a guard with no crash. */
    char later[96];                    /* Reason after the fourth reset. */
    char guarded[128];                 /* Short buffer with guard bytes behind the capacity. */
    size_t n;                          /* Text length returned by the formatter. */
    size_t cap;                        /* Capacity of guarded that the truncation case uses. */

    n = pd_guard_reason(&fresh, fresh_buf, sizeof(fresh_buf));
    CHECK(n == strlen(fresh_buf) && n < sizeof(fresh_buf));
    CHECK(pd_guard_step(&g, PD_RST_PANIC, NULL) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_HANG, NULL) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_TASK_WDT, NULL) == PD_GUARD_SAFE);
    // The recent kinds are the last three resets, oldest first. The numbers are the pd_boot_entry_t kinds that the saved
    // boot history stores: panic 2, task watchdog 4, hang 8.
    CHECK(g.recent_n == 3 && g.recent[0] == 2 && g.recent[1] == 8 && g.recent[2] == 4);
    n = pd_guard_reason(&g, buf, sizeof(buf));
    CHECK(n == strlen(buf) && n < sizeof(buf));
    CHECK(strcmp(buf, fresh_buf) != 0); /* A formatter that ignores the guard writes the fresh text again. */

    // A fourth reset in safe mode drops the oldest kind, so the reason changes with the saved kinds.
    CHECK(pd_guard_step(&g, PD_RST_HANG, NULL) == PD_GUARD_SAFE);
    CHECK(g.recent_n == 3 && g.recent[0] == 8 && g.recent[1] == 4 && g.recent[2] == 8);
    n = pd_guard_reason(&g, later, sizeof(later));
    CHECK(n == strlen(later) && n < sizeof(later));
    CHECK(strcmp(buf, later) != 0); /* A formatter that ignores recent[] gives the same text twice. */

    // A buffer shorter than the full text keeps its prefix, stays terminated, and leaves the bytes behind it intact.
    CHECK(strlen(later) > 3); /* Precondition of the truncation: the full text is longer than the short capacity. */
    cap = strlen(later) / 2 + 1;
    memset(guarded, '#', sizeof(guarded));
    n = pd_guard_reason(&g, guarded, cap);
    CHECK(strlen(guarded) == cap - 1 && memcmp(guarded, later, cap - 1) == 0);
    CHECK(n == strlen(guarded));
    CHECK(guarded[cap] == '#' && guarded[sizeof(guarded) - 1] == '#');
    // A zero cap writes nothing.
    guarded[0] = 'x';
    CHECK(pd_guard_reason(&g, guarded, 0) == 0);
    CHECK(guarded[0] == 'x');

    // A non-crash reset clears the list, so the crash text goes away and the fresh text comes back.
    CHECK(pd_guard_step(&g, PD_RST_NORMAL, NULL) == PD_GUARD_RUN);
    CHECK(g.recent_n == 0);
    n = pd_guard_reason(&g, buf, sizeof(buf));
    CHECK(n == strlen(buf) && !strcmp(buf, fresh_buf));
}

// (l) pd_boot_push appends, drops the oldest entry when full, and clamps a count above max.
static void test_push(void)
{
    pd_boot_entry_t list[PD_GUARD_HISTORY];
    pd_boot_entry_t before[PD_GUARD_HISTORY];
    pd_boot_entry_t e;
    size_t n = 0;
    size_t i;

    memset(list, 0, sizeof(list));
    memset(&e, 0, sizeof(e));
    e.kind = PD_RST_PANIC;
    e.slot = 1;
    snprintf(e.version, sizeof(e.version), "0.1.9");
    n = pd_boot_push(list, n, PD_GUARD_HISTORY, &e);
    CHECK(n == 1);
    CHECK(list[0].kind == PD_RST_PANIC);
    CHECK(list[0].slot == 1);
    CHECK(strcmp(list[0].version, "0.1.9") == 0);

    // Seven more pushes into a five-entry list keep the newest five in order.
    for (i = 0; i < PD_GUARD_HISTORY + 2; i++) {
        memset(&e, 0, sizeof(e));
        e.kind = (uint8_t)(PD_RST_PANIC + i);
        e.slot = (uint8_t)(i % 2);
        snprintf(e.version, sizeof(e.version), "v%u", (unsigned)i);
        n = pd_boot_push(list, n, PD_GUARD_HISTORY, &e);
    }
    CHECK(n == PD_GUARD_HISTORY);
    for (i = 0; i < PD_GUARD_HISTORY; i++) {
        char want[22];
        snprintf(want, sizeof(want), "v%u", (unsigned)(i + 2));
        CHECK(strcmp(list[i].version, want) == 0);
        CHECK(list[i].kind == (uint8_t)(PD_RST_PANIC + i + 2));
        CHECK(list[i].slot == (uint8_t)((i + 2) % 2));
    }

    // A count above max is clamped: the oldest of the max entries drops.
    memcpy(before, list, sizeof(before));
    memset(&e, 0, sizeof(e));
    snprintf(e.version, sizeof(e.version), "new");
    n = pd_boot_push(list, PD_GUARD_HISTORY + 2, PD_GUARD_HISTORY, &e);
    CHECK(n == PD_GUARD_HISTORY);
    for (i = 0; i < PD_GUARD_HISTORY - 1; i++) {
        CHECK(strcmp(list[i].version, before[i + 1].version) == 0);
    }
    CHECK(strcmp(list[PD_GUARD_HISTORY - 1].version, "new") == 0);

    n = pd_boot_push(list, 0, 0, &e);
    CHECK(n == 0);
}

int main(void)
{
    test_normal_to_safe();
    test_mixed_crash_and_hang();
    test_safe_to_switch();
    test_switch_once();
    test_software_restart();
    test_non_crash_resets();
    test_power_on();
    test_healthy_keeps_safe();
    test_invalid_magic();
    test_record_flag();
    test_reason();
    test_push();
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
