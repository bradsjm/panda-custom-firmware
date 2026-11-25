/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests of pd_ha_owed.c: the owed Home Assistant broker work of one connection.
 * Owner: core. Contract: pd_ha_owed.h.
 *
 * Contract: a broker connection owes availability, discovery, and subscriptions; an item stays owed until a pass of
 * the same connection reports success; a failed item waits exactly its own retry delay, also when other items are
 * requested or fail meanwhile; a requested item runs at the next pass; a request during a pass is kept, also when the
 * pass fails that item; a pass that ends after a disconnect or a reconnect changes nothing.
 * Defect that makes the tests fail: work that is cleared before it runs and never owed again (the defect seen on the
 * PWR on 2026-11-25, where a failed discovery publish after "Broker connected" was never retried), a request lost
 * during a pass, a retry that runs early or never, a request or failure that moves the retry of another item, or a
 * stale pass that delays or clears the work of a new connection.
 * Why no stronger test exists: pd_ha.c needs esp-mqtt and FreeRTOS and has no host runner; these decisions are all in
 * pd_ha_owed.c, so literal connect, pass, and failure sequences are the strongest host check.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pd_ha_owed.h"

/** Number of checks run and number of checks failed. */
static int g_checks, g_failed;

#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/** Item bits written as literals, so a changed header value fails the tests. */
#define AVAIL 1u
#define DISC 2u
#define SUBS 4u

/** Returns a record after one broker connection. */
static pd_ha_owed_t connected_state(void)
{
    pd_ha_owed_t s;

    memset(&s, 0, sizeof(s));
    pd_ha_owed_connect(&s);
    return s;
}

/** A connection owes every item once, and a pass that succeeds leaves nothing owed. */
static void test_connect_owes_all_once(void)
{
    pd_ha_owed_t s = connected_state();
    uint32_t gen = 0;

    CHECK(pd_ha_owed_take(&s, 100, &gen) == (AVAIL | DISC | SUBS));
    CHECK(pd_ha_owed_take(&s, 100, &gen) == 0);
    CHECK(pd_ha_owed_done(&s, gen, 0, 100, 5000000));
    CHECK(pd_ha_owed_take(&s, 200, &gen) == 0);
}

/** A failed item is owed again alone and runs exactly at the retry time, then success clears it. */
static void test_failure_retries_at_delay(void)
{
    pd_ha_owed_t s = connected_state();
    uint32_t gen = 0;

    CHECK(pd_ha_owed_take(&s, 1000, &gen) == (AVAIL | DISC | SUBS));
    CHECK(pd_ha_owed_done(&s, gen, DISC, 1000, 5000000));
    CHECK(pd_ha_owed_take(&s, 5000999, &gen) == 0);
    CHECK(pd_ha_owed_take(&s, 5001000, &gen) == DISC);
    CHECK(pd_ha_owed_done(&s, gen, 0, 5001000, 5000000));
    CHECK(pd_ha_owed_take(&s, 99000000, &gen) == 0);
}

/** A request that arrives during a pass runs at the next pass, also when the pass fails that same item. */
static void test_request_during_pass_is_kept(void)
{
    pd_ha_owed_t s = connected_state();
    uint32_t gen = 0;

    CHECK(pd_ha_owed_take(&s, 10, &gen) == (AVAIL | DISC | SUBS));
    pd_ha_owed_request(&s, DISC);
    CHECK(pd_ha_owed_done(&s, gen, 0, 10, 5000000));
    CHECK(pd_ha_owed_take(&s, 10, &gen) == DISC);

    pd_ha_owed_request(&s, DISC);
    CHECK(pd_ha_owed_done(&s, gen, DISC, 20, 5000000));
    CHECK(pd_ha_owed_take(&s, 20, &gen) == DISC);
    CHECK(pd_ha_owed_done(&s, gen, 0, 20, 5000000));
    CHECK(pd_ha_owed_take(&s, 99000000, &gen) == 0);
}

/** Each failed item keeps its own retry time: a later failure of another item does not postpone it. */
static void test_retry_times_are_per_item(void)
{
    pd_ha_owed_t s = connected_state();
    uint32_t gen = 0;

    CHECK(pd_ha_owed_take(&s, 0, &gen) == (AVAIL | DISC | SUBS));
    CHECK(pd_ha_owed_done(&s, gen, SUBS, 0, 5000000));
    pd_ha_owed_request(&s, DISC);
    CHECK(pd_ha_owed_take(&s, 4000000, &gen) == DISC);
    CHECK(pd_ha_owed_done(&s, gen, DISC, 4000000, 5000000));
    CHECK(pd_ha_owed_take(&s, 4999999, &gen) == 0);
    CHECK(pd_ha_owed_take(&s, 5000000, &gen) == SUBS);
    CHECK(pd_ha_owed_done(&s, gen, 0, 5000000, 5000000));
    CHECK(pd_ha_owed_take(&s, 8999999, &gen) == 0);
    CHECK(pd_ha_owed_take(&s, 9000000, &gen) == DISC);
}

/** A request runs its items at once while other failed items keep their retry time; a requested waiting item runs now. */
static void test_request_keeps_other_retries(void)
{
    pd_ha_owed_t s = connected_state();
    uint32_t gen = 0;

    CHECK(pd_ha_owed_take(&s, 0, &gen) == (AVAIL | DISC | SUBS));
    CHECK(pd_ha_owed_done(&s, gen, DISC | SUBS | 0x80u, 0, 5000000));
    pd_ha_owed_request(&s, 0);
    pd_ha_owed_request(&s, 0x80u);
    CHECK(pd_ha_owed_take(&s, 1000000, &gen) == 0);
    pd_ha_owed_request(&s, AVAIL | DISC);
    CHECK(pd_ha_owed_take(&s, 1000000, &gen) == (AVAIL | DISC));
    CHECK(pd_ha_owed_done(&s, gen, 0, 1000000, 5000000));
    CHECK(pd_ha_owed_take(&s, 4999999, &gen) == 0);
    CHECK(pd_ha_owed_take(&s, 5000000, &gen) == SUBS);
}

/** A pass that ends after a disconnect, or after a disconnect and a new connection, changes nothing. */
static void test_stale_pass_is_discarded(void)
{
    pd_ha_owed_t s = connected_state();
    uint32_t gen = 0;

    CHECK(pd_ha_owed_take(&s, 50, &gen) == (AVAIL | DISC | SUBS));
    pd_ha_owed_disconnect(&s);
    CHECK(!pd_ha_owed_done(&s, gen, DISC, 50, 5000000));
    CHECK(pd_ha_owed_take(&s, 60, &gen) == 0);

    pd_ha_owed_connect(&s);
    CHECK(pd_ha_owed_take(&s, 70, &gen) == (AVAIL | DISC | SUBS));
    pd_ha_owed_disconnect(&s);
    pd_ha_owed_connect(&s);
    CHECK(!pd_ha_owed_done(&s, gen, AVAIL | DISC | SUBS, 70, 5000000));
    CHECK(pd_ha_owed_take(&s, 70, &gen) == (AVAIL | DISC | SUBS));
}

/** A retry time past the end of the clock range saturates instead of wrapping to an early time. */
static void test_retry_time_saturates(void)
{
    pd_ha_owed_t s = connected_state();
    uint32_t gen = 0;

    CHECK(pd_ha_owed_take(&s, INT64_MAX - 10, &gen) == (AVAIL | DISC | SUBS));
    CHECK(pd_ha_owed_done(&s, gen, AVAIL, INT64_MAX - 10, 5000000));
    CHECK(pd_ha_owed_take(&s, INT64_MAX - 1, &gen) == 0);
    CHECK(pd_ha_owed_take(&s, INT64_MAX, &gen) == AVAIL);
}

int main(void)
{
    test_connect_owes_all_once();
    test_failure_retries_at_delay();
    test_request_during_pass_is_kept();
    test_request_keeps_other_retries();
    test_retry_times_are_per_item();
    test_stale_pass_is_discarded();
    test_retry_time_saturates();
    printf("ha_owed: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
