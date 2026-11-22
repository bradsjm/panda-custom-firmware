/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
// Host tests for pd_bootguard.c: crash and hang counting, safe mode, the slot switch, and the saved boot history.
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
        a = pd_guard_step(g, kind);
    }
    return a;
}

// Checks the plain-language reset names and the crash classification.
static void test_names(void)
{
    CHECK(strcmp(pd_reset_name(PD_RST_NORMAL), "restart") == 0);
    CHECK(strcmp(pd_reset_name(PD_RST_POWER_ON), "power on") == 0);
    CHECK(strcmp(pd_reset_name(PD_RST_PANIC), "panic") == 0);
    CHECK(strcmp(pd_reset_name(PD_RST_INT_WDT), "interrupt watchdog") == 0);
    CHECK(strcmp(pd_reset_name(PD_RST_TASK_WDT), "task watchdog") == 0);
    CHECK(strcmp(pd_reset_name(PD_RST_OTHER_WDT), "watchdog") == 0);
    CHECK(strcmp(pd_reset_name(PD_RST_BROWNOUT), "brownout") == 0);
    CHECK(strcmp(pd_reset_name(PD_RST_SWITCHED), "switched") == 0);
    CHECK(strcmp(pd_reset_name(PD_RST_HANG), "hang") == 0);

    CHECK(pd_reset_is_crash(PD_RST_PANIC));
    CHECK(pd_reset_is_crash(PD_RST_INT_WDT));
    CHECK(pd_reset_is_crash(PD_RST_TASK_WDT));
    CHECK(pd_reset_is_crash(PD_RST_OTHER_WDT));
    CHECK(pd_reset_is_crash(PD_RST_HANG));
    CHECK(!pd_reset_is_crash(PD_RST_NORMAL));
    CHECK(!pd_reset_is_crash(PD_RST_POWER_ON));
    CHECK(!pd_reset_is_crash(PD_RST_BROWNOUT));
    CHECK(!pd_reset_is_crash(PD_RST_SWITCHED));
}

// (a) Three crash resets in a row on a normal boot give RUN, RUN, SAFE and clear the count.
static void test_normal_to_safe(void)
{
    pd_guard_t g = mk_guard(0, 0);

    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(g.fails == 1);
    CHECK(g.safe == 0);
    CHECK(pd_guard_step(&g, PD_RST_INT_WDT) == PD_GUARD_RUN);
    CHECK(g.fails == 2);
    CHECK(g.safe == 0);
    CHECK(pd_guard_step(&g, PD_RST_TASK_WDT) == PD_GUARD_SAFE);
    CHECK(g.fails == 0);
    CHECK(g.safe == 1);
    CHECK(g.fell_back == 0);
    CHECK(g.magic == PD_GUARD_MAGIC);
}

// (b) Hang and crash resets count together; every mix of three reaches safe mode.
static void test_mixed_crash_and_hang(void)
{
    pd_guard_t g = mk_guard(0, 0);

    CHECK(pd_guard_step(&g, PD_RST_HANG) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(g.fails == 2);
    CHECK(pd_guard_step(&g, PD_RST_HANG) == PD_GUARD_SAFE);
    CHECK(g.safe == 1);

    g = mk_guard(0, 0);
    CHECK(crashes(&g, PD_RST_HANG, 3) == PD_GUARD_SAFE);

    // A non-crash reset between a hang and a crash restarts the count.
    g = mk_guard(0, 0);
    CHECK(pd_guard_step(&g, PD_RST_HANG) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_NORMAL) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_HANG) == PD_GUARD_RUN);
    CHECK(g.fails == 2);
    CHECK(g.safe == 0);
}

// (c) In safe mode, every boot returns SAFE, and 3 more crash or hang resets return SWITCH.
static void test_safe_to_switch(void)
{
    pd_guard_t g = mk_guard(0, 0);

    CHECK(crashes(&g, PD_RST_PANIC, 3) == PD_GUARD_SAFE);
    CHECK(pd_guard_step(&g, PD_RST_HANG) == PD_GUARD_SAFE);
    CHECK(g.fails == 1);
    CHECK(g.safe == 1);
    CHECK(pd_guard_step(&g, PD_RST_TASK_WDT) == PD_GUARD_SAFE);
    CHECK(g.fails == 2);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_SWITCH);
    CHECK(g.fails == 0);
    CHECK(g.fell_back == 1);
    CHECK(g.safe == 1);  // A switch that cannot happen leaves the boot in safe mode.
    CHECK(g.magic == PD_GUARD_MAGIC);

    // The restart of the switch itself is a software restart and leaves safe mode.
    CHECK(pd_guard_step(&g, PD_RST_NORMAL) == PD_GUARD_RUN);
    CHECK(g.safe == 0);
    CHECK(g.fell_back == 1);
}

// (d) The switch happens once: later crashes stay in safe mode until a healthy run or a power-on reset.
static void test_switch_once(void)
{
    pd_guard_t g = mk_safe(0, 1);

    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_SAFE);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_SAFE);
    CHECK(pd_guard_step(&g, PD_RST_HANG) == PD_GUARD_SAFE);
    CHECK(g.fails == 0);
    CHECK(g.fell_back == 1);
    CHECK(g.safe == 1);
    CHECK(crashes(&g, PD_RST_PANIC, 30) == PD_GUARD_SAFE);

    // A healthy run allows one more switch, and safe mode stays.
    pd_guard_healthy(&g);
    CHECK(g.safe == 1);
    CHECK(g.fell_back == 0);
    CHECK(crashes(&g, PD_RST_PANIC, 2) == PD_GUARD_SAFE);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_SWITCH);
    CHECK(crashes(&g, PD_RST_PANIC, 3) == PD_GUARD_SAFE);

    // A power-on reset also allows a later fallback, from normal mode through safe mode.
    g = mk_guard(0, 1);
    CHECK(pd_guard_step(&g, PD_RST_POWER_ON) == PD_GUARD_RUN);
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

    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_NORMAL) == PD_GUARD_RUN);
    CHECK(g.fails == 0);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(g.fails == 1);

    // Safe mode ends with a software restart, and the next crashes start again from zero.
    g = mk_safe(2, 0);
    CHECK(pd_guard_step(&g, PD_RST_NORMAL) == PD_GUARD_RUN);
    CHECK(g.safe == 0);
    CHECK(g.fails == 0);
    CHECK(crashes(&g, PD_RST_PANIC, 2) == PD_GUARD_RUN);
    CHECK(g.safe == 0);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_SAFE);
}

// (f) Brownout and normal resets never count; both clear safe mode and the count.
static void test_non_crash_resets(void)
{
    pd_guard_t g = mk_guard(0, 0);
    unsigned i;

    for (i = 0; i < 100; i++) {
        CHECK(pd_guard_step(&g, PD_RST_BROWNOUT) == PD_GUARD_RUN);
        CHECK(g.fails == 0);
        CHECK(pd_guard_step(&g, PD_RST_NORMAL) == PD_GUARD_RUN);
        CHECK(g.fails == 0);
        CHECK(g.fell_back == 0);
        CHECK(g.safe == 0);
    }
    g = mk_guard(0, 1);
    CHECK(pd_guard_step(&g, PD_RST_BROWNOUT) == PD_GUARD_RUN);
    CHECK(g.fell_back == 1);

    g = mk_safe(1, 0);
    CHECK(pd_guard_step(&g, PD_RST_BROWNOUT) == PD_GUARD_RUN);
    CHECK(g.safe == 0);
    CHECK(g.fails == 0);
}

// (g) A power-on reset clears the count, safe mode, the fallback mark, and the recent list.
static void test_power_on(void)
{
    pd_guard_t g = mk_safe(2, 1);

    g.recent_n = 2;
    CHECK(pd_guard_step(&g, PD_RST_POWER_ON) == PD_GUARD_RUN);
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
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_SAFE);

    // In safe mode, a healthy run then 2 crashes do not switch; the third does.
    g = mk_safe(0, 0);
    CHECK(crashes(&g, PD_RST_HANG, 2) == PD_GUARD_SAFE);
    pd_guard_healthy(&g);
    CHECK(crashes(&g, PD_RST_HANG, 2) == PD_GUARD_SAFE);
    CHECK(g.safe == 1);
    CHECK(pd_guard_step(&g, PD_RST_HANG) == PD_GUARD_SWITCH);
}

// (i) An invalid magic starts clean; the reset that reveals it does not count.
static void test_invalid_magic(void)
{
    pd_guard_t g;

    memset(&g, 0xAB, sizeof(g));  // Garbage from fresh RTC memory.
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(g.magic == PD_GUARD_MAGIC);
    CHECK(g.fails == 0);
    CHECK(g.fell_back == 0);
    CHECK(g.safe == 0);
    CHECK(g.recent_n == 0);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(g.fails == 1);
}

// (j) The safe-mode reason names the last crash and hang kinds, oldest first, and fits any buffer.
static void test_reason(void)
{
    pd_guard_t g = mk_guard(0, 0);
    char buf[96];
    char small[8];
    size_t n;

    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_HANG) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_TASK_WDT) == PD_GUARD_SAFE);
    n = pd_guard_reason(&g, buf, sizeof(buf));
    CHECK(strcmp(buf, "repeated crashes: panic, hang, task watchdog") == 0);
    CHECK(n == strlen(buf));

    // A fourth reset in safe mode drops the oldest kind.
    CHECK(pd_guard_step(&g, PD_RST_HANG) == PD_GUARD_SAFE);
    pd_guard_reason(&g, buf, sizeof(buf));
    CHECK(strcmp(buf, "repeated crashes: hang, task watchdog, hang") == 0);

    // A short buffer truncates and stays terminated; a zero cap writes nothing.
    n = pd_guard_reason(&g, small, sizeof(small));
    CHECK(n == strlen(small));
    CHECK(n == sizeof(small) - 1);
    CHECK(strncmp(small, "repeate", 7) == 0);
    small[0] = 'x';
    CHECK(pd_guard_reason(&g, small, 0) == 0);
    CHECK(small[0] == 'x');

    // A non-crash reset clears the list.
    CHECK(pd_guard_step(&g, PD_RST_NORMAL) == PD_GUARD_RUN);
    CHECK(g.recent_n == 0);
    pd_guard_reason(&g, buf, sizeof(buf));
    CHECK(strcmp(buf, "repeated crashes") == 0);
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

// Reference state used by the randomized comparison.
typedef struct {
    uint32_t magic;
    uint8_t fails;
    uint8_t fell_back;
    uint8_t safe;
} model_t;

// Reference model of the contract rules: a straight table, independent of the implementation.
static pd_guard_action_t model_step(model_t *m, pd_reset_t r)
{
    // Crash kinds by enum value: normal, power_on, panic, int_wdt, task_wdt, other_wdt, brownout, switched, hang.
    static const bool crash[9] = {false, false, true, true, true, true, false, false, true};

    if (m->magic != PD_GUARD_MAGIC || r == PD_RST_POWER_ON) {
        m->magic = PD_GUARD_MAGIC;
        m->fails = 0;
        m->fell_back = 0;
        m->safe = 0;
        return PD_GUARD_RUN;
    }
    if (!crash[r]) {
        m->fails = 0;
        m->safe = 0;
        return PD_GUARD_RUN;
    }
    m->fails = (uint8_t)(m->fails + 1);
    if (m->fails < PD_GUARD_MAX_FAILS) {
        return m->safe ? PD_GUARD_SAFE : PD_GUARD_RUN;
    }
    m->fails = 0;
    if (!m->safe) {
        m->safe = 1;
        return PD_GUARD_SAFE;
    }
    if (m->fell_back == 0) {
        m->fell_back = 1;
        return PD_GUARD_SWITCH;
    }
    return PD_GUARD_SAFE;
}

// (k) 20000 random resets and healthy calls must match the reference model in every step.
static void test_random_sequence(void)
{
    pd_guard_t g;
    model_t m;
    unsigned i;

    memset(&g, 0, sizeof(g));  // Invalid magic, like unused RTC memory.
    memset(&m, 0, sizeof(m));
    srand(20261102);
    for (i = 0; i < 20000; i++) {
        pd_reset_t r = (pd_reset_t)(rand() % 9);
        pd_guard_action_t got = pd_guard_step(&g, r);
        pd_guard_action_t want = model_step(&m, r);

        CHECK(got == want);
        CHECK(g.magic == m.magic);
        CHECK(g.fails == m.fails);
        CHECK(g.fell_back == m.fell_back);
        CHECK(g.safe == m.safe);
        if (rand() % 7 == 0) {
            pd_guard_healthy(&g);
            m.fails = 0;
            m.fell_back = 0;
            CHECK(g.fails == m.fails);
            CHECK(g.fell_back == m.fell_back);
            CHECK(g.safe == m.safe);
        }
    }
}

int main(void)
{
    test_names();
    test_normal_to_safe();
    test_mixed_crash_and_hang();
    test_safe_to_switch();
    test_switch_once();
    test_software_restart();
    test_non_crash_resets();
    test_power_on();
    test_healthy_keeps_safe();
    test_invalid_magic();
    test_reason();
    test_push();
    test_random_sequence();
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
