/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for the request hub of products/breath/main/breath_control_logic.c.
 *
 * Contract under test: a request executes only within 100000 us of admission, the queue holds four requests, six
 * completion slots carry a generation that a stale ticket cannot read, a waiter waits 150000 us and then releases
 * its reference to the owner's late completion, and an OTA kill generation invalidates a queued request with 409.
 * These are the contract.md sections 6.3, 6.4, and 10 slice 2 values.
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

/** Returns one valid blower request. */
static breath_request_t blower_request(void)
{
    breath_request_t request;

    memset(&request, 0, sizeof(request));
    request.kind = BREATH_REQUEST_BLOWER;
    request.duration_ms = 1000;
    request.on = true;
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
    breath_request_t request = blower_request();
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
    CHECK(item.request.kind == BREATH_REQUEST_BLOWER);
    breath_hub_finish(&hub, &item, breath_result_make(BREATH_STATUS_STARTED, BREATH_REASON_STARTED));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 100000u, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_STARTED);
}

/*
 * Contract: the queue holds four requests, the hub has six completion slots, and a full queue rejects with 503.
 * Defect: a queue or a slot table that accepts one entry too many, or a release that does not return every slot.
 * Why no stronger test: these are the fixed capacities of contract.md section 6.3; the owner loop only drains them.
 */
static void test_queue_depth_and_slots(void)
{
    breath_hub_t hub;
    breath_request_t request = blower_request();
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
 * Contract: a waiter waits 150000 us, then returns a 503 timeout and leaves the slot to the owner's late completion,
 * which frees it. A reused slot has a new generation, so an old ticket reads 503. Defect: a timeout that frees the
 * slot early, a late completion that writes another request's result, or a generation that does not advance on
 * release. Why no stronger test: the waiter and owner halves are both pure hub operations; the task that calls them
 * cannot run on the host.
 */
static void test_slot_generations_and_late_completion(void)
{
    breath_hub_t hub;
    breath_request_t request = blower_request();
    uint16_t slot;
    uint32_t generation;
    uint32_t first_generation;
    breath_result_t rejected;
    breath_result_t result;
    breath_queue_item_t item;

    breath_hub_init(&hub);
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    first_generation = generation;
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(breath_hub_next(&hub, 10u, &item));
    breath_hub_finish(&hub, &item, breath_result_make(BREATH_STATUS_STARTED, BREATH_REASON_STARTED));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 10u, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_STARTED);
    CHECK(breath_hub_slots_used(&hub) == 0u);
    CHECK(breath_hub_wait(&hub, slot, first_generation, 0u, 10u, &result) == BREATH_WAIT_STALE);
    CHECK(result.reason == BREATH_REASON_EXPIRED);

    /* A reused slot has a new generation, so an old ticket cannot read its result. */
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    CHECK(generation != first_generation);
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(breath_hub_next(&hub, 10u, &item));
    breath_hub_finish(&hub, &item, breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_ACTIVE_TEST));
    CHECK(breath_hub_wait(&hub, slot, first_generation, 0u, 10u, &result) == BREATH_WAIT_STALE);
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 10u, &result) == BREATH_WAIT_DONE);
    CHECK(result.status == BREATH_STATUS_CONFLICT);

    /* A waiter that timed out leaves the slot to the owner's late completion, which then frees it. */
    breath_hub_init(&hub);
    CHECK(breath_hub_reserve(&hub, &slot, &generation));
    CHECK(breath_hub_submit(&hub, &request, 0u, slot, generation, &rejected));
    CHECK(breath_hub_next(&hub, 10u, &item));
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 149999u, &result) == BREATH_WAIT_PENDING);
    CHECK(breath_hub_wait(&hub, slot, generation, 0u, 150000u, &result) == BREATH_WAIT_TIMEOUT);
    CHECK(result.reason == BREATH_REASON_EXPIRED);
    breath_hub_finish(&hub, &item, breath_result_make(BREATH_STATUS_STARTED, BREATH_REASON_STARTED));
    CHECK(breath_hub_slots_used(&hub) == 0u);
}

static void test_kill_generation_invalidates_queued(void)
{
    breath_hub_t hub;
    breath_request_t request = blower_request();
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
    RUN(test_kill_generation_invalidates_queued);
    REPORT();
}
