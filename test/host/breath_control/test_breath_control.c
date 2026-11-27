/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for the request hub of products/breath/main/breath_control_logic.c.
 *
 * Contract under test: a request executes only within 100000 us of admission, the queue holds four requests, six
 * completion slots carry a generation that a stale ticket cannot read, a queued waiter times out at 150000 us while
 * a request the owner is executing stays pending until it completes, and an OTA kill generation invalidates a queued
 * request with 409. These are the contract.md sections 6.3, 6.4, and 10 slice 2 values.
 *
 * Defect it detects: an expired request that still executes, a queue that accepts a fifth request, a reused or
 * completed slot that returns another request's result, a timed-out waiter that leaks its slot, or a kill
 * generation that leaves a queued request executable.
 *
 * Why no stronger test covers it: the owner loop that drains the hub lives in breath_control.c and needs the
 * ESP-IDF task and network stack, so it cannot link on the host. The hub is the pure decision that loop drives;
 * the GPIO writes and the physical interrupt remain hardware checks.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_control_logic.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _b = g_fail; fn(); printf("%s %s\n", g_fail == _b ? "ok  " : "FAIL", #fn); } while (0)
#define REPORT() do { printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail ? 1 : 0; } while (0)

/** Returns one valid drying-stop request. */
static breath_request_t drying_stop_request(void)
{
    breath_request_t request;

    memset(&request, 0, sizeof(request));
    request.cmd = BREATH_CMD_DRYING_STOP;
    return request;
}

/*
 * Contract: a request still executes at 100000 us after admission and is rejected with 503 after it. Defect: a
 * deadline comparison that rejects the boundary or lets an expired request execute. Why no stronger test: the
 * owner loop's call site needs ESP-IDF; the hub expiry itself is the decision.
 */
static void test_expired_command(void)
{
    breath_hub_t hub;
    breath_request_t request = drying_stop_request();
    uint16_t slot;
    uint32_t generation;
    breath_result_t rejected;
    breath_result_t result;
    breath_queue_item_t item;

    breath_hub_init(&hub);
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(!breath_hub_next(&hub, 100001u, &item));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 100001u, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_UNAVAILABLE && result.reason == BREATH_REASON_EXPIRED);
    CHECK(breath_hub_slots_used(&hub) == 0u);

    /* Exactly at the 100000 us deadline the request still executes. */
    breath_hub_init(&hub);
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(breath_hub_next(&hub, 100000u, &item));
    CHECK(item.slot == slot && item.slot_generation == generation);
    CHECK(item.request.cmd == BREATH_CMD_DRYING_STOP);
    breath_hub_finish(&hub, &item, breath_result_make(BREATH_STATUS_OK, BREATH_REASON_COMPLETED));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 100000u, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_OK);
}

/*
 * Contract: the queue holds four requests, the hub has six completion slots, and a full queue rejects with 503.
 * Defect: a queue or a slot table that accepts one entry too many, or a release that does not return every slot.
 * Why no stronger test: these are the fixed capacities of contract.md section 6.3; the owner loop only drains them.
 */
static void test_queue_depth_and_slots(void)
{
    breath_hub_t hub;
    breath_request_t request = drying_stop_request();
    breath_result_t rejected;
    breath_queue_item_t item;
    uint16_t slots[6];
    uint32_t generations[6];
    unsigned i;

    breath_hub_init(&hub);
    for (i = 0; i < 4u; i++) {
        CHECK(breath_hub_submit(&hub, &request, 0u, BREATH_SLOT_NONE, 0u, &rejected));
    }
    CHECK(!breath_hub_submit(&hub, &request, 0u, BREATH_SLOT_NONE, 0u, &rejected));
    CHECK(rejected.status == BREATH_STATUS_UNAVAILABLE && rejected.reason == BREATH_REASON_QUEUE_FULL);
    for (i = 0; i < 4u; i++) {
        CHECK(breath_hub_next(&hub, 0u, &item));
    }
    CHECK(!breath_hub_next(&hub, 0u, &item));

    breath_hub_init(&hub);
    for (i = 0; i < 6u; i++) {
        CHECK(breath_hub_reserve(&hub, &slots[i], &generations[i]));
    }
    CHECK(!breath_hub_reserve(&hub, &slots[0], &generations[0]));
    CHECK(breath_hub_slots_used(&hub) == 6u);
    for (i = 0; i < 6u; i++) {
        breath_hub_release(&hub, slots[i], generations[i]);
    }
    CHECK(breath_hub_slots_used(&hub) == 0u);
}

/*
 * Contract: a reused slot carries the next generation, so an old ticket reads 503 and a late completion of the old
 * request cannot write the result of the request that now owns the slot; a queued request that times out waits
 * 150000 us, returns 503, and keeps its slot until the owner drains it, which refuses the request as too old.
 * Defect: a late completion that writes another request's result, a timeout that frees the slot early, a queued
 * request that still executes after its waiter left, or a generation that does not advance on release. Why no
 * stronger test: the waiter and owner halves are both pure hub operations; the task that calls them cannot run on
 * the host.
 */
static void test_slot_generations_and_late_completion(void)
{
    breath_hub_t hub;
    breath_request_t request = drying_stop_request();
    uint16_t slot;
    uint16_t first_slot;
    uint32_t generation;
    uint32_t first_generation;
    breath_result_t rejected;
    breath_result_t result;
    breath_queue_item_t item;
    breath_queue_item_t first_item; /* Queue item of the first request, replayed as its late completion. */

    breath_hub_init(&hub);
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    first_slot = slot;
    first_generation = generation;
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(breath_hub_next(&hub, 10u, &first_item));
    breath_hub_finish(&hub, &first_item, breath_result_make(BREATH_STATUS_OK, BREATH_REASON_COMPLETED));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 10u, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_OK);
    CHECK(breath_hub_slots_used(&hub) == 0u);
    CHECK(breath_hub_wait(&hub, slot, first_generation, 0u, 10u, &result) == BREATH_WAIT_STALE);
    CHECK(result.reason == BREATH_REASON_EXPIRED);

    /* The same slot is reused with the next generation: an old ticket reads 503, not the new result. */
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    CHECK(slot == first_slot && generation == first_generation + 1u);
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(breath_hub_next(&hub, 10u, &item));
    CHECK(breath_hub_wait(&hub, slot, first_generation, 0u, 10u, &result) == BREATH_WAIT_STALE);
    /* A late completion of the old request must not complete the request that now owns the slot. */
    breath_hub_finish(&hub, &first_item, breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_EXPIRED));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 10u, &result) == BREATH_WAIT_PENDING);
    breath_hub_finish(&hub, &item, breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_LOCKED));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 10u, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_CONFLICT && result.reason == BREATH_REASON_LOCKED);

    /* A queued request that times out is refused by the owner as too old, so it never starts. */
    breath_hub_init(&hub);
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 149999u, &result) == BREATH_WAIT_PENDING);
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 150000u, &result) == BREATH_WAIT_TIMEOUT);
    CHECK(result.reason == BREATH_REASON_EXPIRED);
    /* The timed-out request still holds its slot for the owner; only the waiter reference is gone. */
    CHECK(breath_hub_slots_used(&hub) == 1u);
    CHECK(!breath_hub_next(&hub, 150001u, &item));
    CHECK(breath_hub_slots_used(&hub) == 0u);
}

/*
 * Contract: the 150000 us waiter deadline bounds only a queued request. A request the owner has started stays
 * BREATH_WAIT_PENDING past that deadline, keeps its waiter reference, and returns the owner result when it
 * completes. Defect: a waiter that returns 503 for a request the owner is executing, so the caller reports a
 * refusal and the change still commits. Why no stronger test: the owner loop and the settings lock live in
 * breath_control.c and pd_settings.c, which need ESP-IDF and NVS; the hub phase is the decision under test.
 */
static void test_executing_slot_stays_pending(void)
{
    breath_hub_t hub;
    breath_request_t request = drying_stop_request();
    uint16_t slot;
    uint32_t generation;
    breath_result_t rejected;
    breath_result_t result;
    breath_queue_item_t item;

    breath_hub_init(&hub);
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(breath_hub_next(&hub, 10u, &item));
    CHECK(hub.slots[slot].phase == BREATH_SLOT_EXECUTING);
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 151000u, &result) == BREATH_WAIT_PENDING);
    CHECK(hub.slots[slot].waiter);
    breath_hub_finish(&hub, &item, breath_result_make(BREATH_STATUS_OK, BREATH_REASON_COMPLETED));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 152000u, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_OK);
    CHECK(breath_hub_slots_used(&hub) == 0u);
}

/*
 * Contract: an OTA start invalidates every queued request; the owner then refuses it with 409 and the OTA reason, so a
 * change submitted before the update never executes. Defect: a queued request admitted under the old kill generation
 * that still executes after the update began. Why no stronger test: the owner task that applies the new kill
 * generation cannot run on the host; the hub decision is the pure half it drives.
 */
static void test_kill_generation_invalidates_queued(void)
{
    breath_hub_t hub;
    breath_request_t request = drying_stop_request();
    uint16_t slot;
    uint32_t generation;
    breath_result_t rejected;
    breath_result_t result;
    breath_queue_item_t item;

    breath_hub_init(&hub);
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    breath_hub_set_kill_generation(&hub, 1u); /* OTA start: queued requests are invalidated. */
    CHECK(!breath_hub_next(&hub, 10u, &item));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 10u, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_CONFLICT && result.reason == BREATH_REASON_OTA);
}

int main(void)
{
    RUN(test_expired_command);
    RUN(test_queue_depth_and_slots);
    RUN(test_slot_generations_and_late_completion);
    RUN(test_executing_slot_stays_pending);
    RUN(test_kill_generation_invalidates_queued);
    REPORT();
}
