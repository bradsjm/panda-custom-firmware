// Host tests for pd_bootguard.c: crash counting, fallback rules, and the saved boot history.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pd_bootguard.h"

static int g_checks, g_failed;

#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// Returns a guard with a valid magic and the given counts.
static pd_guard_t mk_guard(uint8_t fails, uint8_t fell_back)
{
    pd_guard_t g = {PD_GUARD_MAGIC, fails, fell_back};
    return g;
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

    CHECK(pd_reset_is_crash(PD_RST_PANIC));
    CHECK(pd_reset_is_crash(PD_RST_INT_WDT));
    CHECK(pd_reset_is_crash(PD_RST_TASK_WDT));
    CHECK(pd_reset_is_crash(PD_RST_OTHER_WDT));
    CHECK(!pd_reset_is_crash(PD_RST_NORMAL));
    CHECK(!pd_reset_is_crash(PD_RST_POWER_ON));
    CHECK(!pd_reset_is_crash(PD_RST_BROWNOUT));
    CHECK(!pd_reset_is_crash(PD_RST_SWITCHED));
}

// (a) Three crash resets in a row from a clean state give RUN, RUN, SWITCH.
static void test_three_crashes(void)
{
    pd_guard_t g = mk_guard(0, 0);

    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(g.fails == 1);
    CHECK(g.fell_back == 0);
    CHECK(pd_guard_step(&g, PD_RST_INT_WDT) == PD_GUARD_RUN);
    CHECK(g.fails == 2);
    CHECK(pd_guard_step(&g, PD_RST_TASK_WDT) == PD_GUARD_SWITCH);
    CHECK(g.fails == 0);
    CHECK(g.fell_back == 1);
    CHECK(g.magic == PD_GUARD_MAGIC);
}

// (b) After a switch, crashes never switch again until a healthy mark or a power-on reset.
static void test_no_second_switch(void)
{
    pd_guard_t g = mk_guard(0, 1);

    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_OTHER_WDT) == PD_GUARD_RUN);
    CHECK(g.fails == 3);
    CHECK(g.fell_back == 1);

    pd_guard_healthy(&g);
    CHECK(g.fails == 0);
    CHECK(g.fell_back == 0);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_SWITCH);

    // A power-on reset after a switch also allows a later fallback.
    g = mk_guard(0, 1);
    CHECK(pd_guard_step(&g, PD_RST_POWER_ON) == PD_GUARD_RUN);
    CHECK(g.fell_back == 0);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_SWITCH);
}

// (c) A software restart between crashes resets the count.
static void test_software_restart(void)
{
    pd_guard_t g = mk_guard(0, 0);

    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_NORMAL) == PD_GUARD_RUN);
    CHECK(g.fails == 0);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(g.fails == 1);
    CHECK(pd_guard_step(&g, PD_RST_NORMAL) == PD_GUARD_RUN);
    CHECK(g.fails == 0);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(g.fails == 2);
    CHECK(g.fell_back == 0);
}

// (d) Brownout and normal resets never count and never switch.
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
    }
    g = mk_guard(0, 1);
    CHECK(pd_guard_step(&g, PD_RST_BROWNOUT) == PD_GUARD_RUN);
    CHECK(g.fell_back == 1);
}

// (e) A power-on reset clears the fallback mark.
static void test_power_on(void)
{
    pd_guard_t g = mk_guard(2, 1);

    CHECK(pd_guard_step(&g, PD_RST_POWER_ON) == PD_GUARD_RUN);
    CHECK(g.fails == 0);
    CHECK(g.fell_back == 0);
    CHECK(g.magic == PD_GUARD_MAGIC);
}

// (f) An invalid magic starts clean; the reset that reveals it does not count.
static void test_invalid_magic(void)
{
    pd_guard_t g;

    memset(&g, 0xAB, sizeof(g));  // Garbage from fresh RTC memory.
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(g.magic == PD_GUARD_MAGIC);
    CHECK(g.fails == 0);
    CHECK(g.fell_back == 0);
    CHECK(pd_guard_step(&g, PD_RST_PANIC) == PD_GUARD_RUN);
    CHECK(g.fails == 1);
}

// (g) pd_boot_push appends, drops the oldest entry when full, and clamps a count above max.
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
} model_t;

// Reference model of the contract rules: a straight table, independent of the implementation.
static pd_guard_action_t model_step(model_t *m, pd_reset_t r)
{
    // Crash kinds by enum value: normal, power_on, panic, int_wdt, task_wdt, other_wdt, brownout, switched.
    static const bool crash[8] = {false, false, true, true, true, true, false, false};

    if (m->magic != PD_GUARD_MAGIC || r == PD_RST_POWER_ON) {
        m->magic = PD_GUARD_MAGIC;
        m->fails = 0;
        m->fell_back = 0;
        return PD_GUARD_RUN;
    }
    if (crash[r]) {
        m->fails = (uint8_t)(m->fails + 1);
        if (m->fails >= PD_GUARD_MAX_FAILS && m->fell_back == 0) {
            m->fails = 0;
            m->fell_back = 1;
            return PD_GUARD_SWITCH;
        }
        return PD_GUARD_RUN;
    }
    m->fails = 0;
    return PD_GUARD_RUN;
}

// (h) 20000 random resets and healthy calls must match the reference model in every step.
static void test_random_sequence(void)
{
    pd_guard_t g;
    model_t m;
    unsigned i;

    memset(&g, 0, sizeof(g));  // Invalid magic, like unused RTC memory.
    memset(&m, 0, sizeof(m));
    srand(20261102);
    for (i = 0; i < 20000; i++) {
        pd_reset_t r = (pd_reset_t)(rand() % 8);
        pd_guard_action_t got = pd_guard_step(&g, r);
        pd_guard_action_t want = model_step(&m, r);

        CHECK(got == want);
        CHECK(g.magic == m.magic);
        CHECK(g.fails == m.fails);
        CHECK(g.fell_back == m.fell_back);
        if (rand() % 7 == 0) {
            pd_guard_healthy(&g);
            m.fails = 0;
            m.fell_back = 0;
            CHECK(g.fails == m.fails);
            CHECK(g.fell_back == m.fell_back);
        }
    }
}

int main(void)
{
    test_names();
    test_three_crashes();
    test_no_second_switch();
    test_software_restart();
    test_non_crash_resets();
    test_power_on();
    test_invalid_magic();
    test_push();
    test_random_sequence();
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
