/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_history.c.
 *
 * Contract under test: system contract 8 "Graph contract" (600 static points, one-second sequence, explicit gaps,
 * exclusive cursor, at most 120 points per page, lost-older flag) and amendment U8.
 *
 * Defect it detects: a missed second that repeats the previous reading or shifts the sequence, a cursor that repeats
 * or skips a point, a next cursor that is not the last included sequence (finding U-4), a page above 120 points,
 * a ring that grows past 600, or a wrap that hides lost history.
 *
 * Why no stronger test covers it: the owner's one-second publication and the JSON serialization are integration
 * concerns; this suite proves the ring and page decisions they consume.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_history.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _b = g_fail; fn(); printf("%s %s\n", g_fail == _b ? "ok  " : "FAIL", #fn); } while (0)

static breath_point_t point(uint32_t s)
{
    breath_point_t p; /* Point under construction. */

    memset(&p, 0, sizeof(p));
    p.s = s;
    p.c = (int16_t)(200 + (int16_t)s);
    p.e = (int16_t)(300 + (int16_t)s);
    p.t = 550;
    p.f = 1u;
    return p;
}

/*
 * Contract: a missed second is a stored point with the sequence, deci temperatures -32768 on chamber, element, and
 * target, and flag 0; the page cursor is exclusive and next is the last included sequence. Defect: a missed second
 * that repeats the previous reading or carries its target, or a cursor that repeats or skips a point. Why no
 * stronger test: the ring is the pure source of both decisions; the JSON page is serialized from it.
 */
static void test_gaps_and_cursor(void)
{
    breath_history_t h;
    breath_history_page_t page;
    breath_point_t p = point(1);

    breath_history_init(&h);
    CHECK(breath_history_get(&h, 0, 120, &page) == 0);
    breath_history_push(&h, &p);
    p = point(4); /* Seconds 2 and 3 are gaps. */
    breath_history_push(&h, &p);
    CHECK(h.count == 4 && h.last_seq == 4);
    CHECK(breath_history_get(&h, 0, 120, &page) == 4);
    CHECK(page.points[0].s == 1 && page.points[1].s == 2 && page.points[2].s == 3 && page.points[3].s == 4);
    CHECK(page.points[1].s == 2u && page.points[1].c == -32768 && page.points[1].e == -32768 &&
          page.points[1].t == -32768 && page.points[1].f == 0u);
    CHECK(page.points[2].s == 3u && page.points[2].c == -32768 && page.points[2].e == -32768 &&
          page.points[2].t == -32768 && page.points[2].f == 0u);
    CHECK(page.points[0].c == 201 && page.points[0].t == 550);
    CHECK(page.next == 4 && !page.lost); /* next is the last included sequence. */
    CHECK(breath_history_get(&h, 2, 120, &page) == 2);
    CHECK(page.points[0].s == 3 && page.points[1].s == 4 && page.next == 4);
    CHECK(breath_history_get(&h, 5, 120, &page) == 0);
    CHECK(page.next == 5 && page.count == 0); /* An empty page keeps the cursor. */
    CHECK(breath_history_get(&h, 4, 120, &page) == 0);
    CHECK(page.next == 4);
}

/*
 * Contract: the ring holds 600 points, a page returns at most 120, and a cursor older than the oldest stored point
 * reports lost history. Defect: a ring that grows past 600, a page above 120 points, or a wrap that hides lost
 * history. Why no stronger test: the ring is the pure store that the owner's one-second publication fills.
 */
static void test_capacity_and_lost(void)
{
    breath_history_t h;
    breath_history_page_t page;
    breath_point_t latest;

    breath_history_init(&h);
    for (uint32_t s = 1; s <= 602; s++) {
        breath_point_t p = point(s);
        breath_history_push(&h, &p);
    }
    CHECK(h.count == 600);
    CHECK(breath_history_latest(&h, &latest) && latest.s == 602);
    CHECK(breath_history_get(&h, 0, 500, &page) == 120); /* One page caps at 120. */
    CHECK(page.points[0].s == 3 && page.points[119].s == 122);
    CHECK(page.next == 122);
    CHECK(breath_history_get(&h, 1, 120, &page) == 120);
    CHECK(page.lost); /* The requested cursor is older than the oldest stored point. */
    CHECK(page.points[0].s == 3);
    CHECK(breath_history_get(&h, 600, 120, &page) == 2);
    CHECK(page.points[0].s == 601 && page.points[1].s == 602);
    CHECK(breath_history_get(&h, 602, 120, &page) == 0 && page.next == 602);
}

/*
 * Contract: breath_history_elapsed is the ring cursor of the one-second graph. An empty ring needs one point, a ring
 * that already holds the second needs none, and a stall of several seconds reports every missed second. Defect: a
 * cursor that skips the first second of a boot, that repeats a second that is already stored, or that reports one
 * second after a multi-second stall so the filter usage and the graph fall behind the uptime. Why no stronger test:
 * the gap test checks the stored points, and only this test pins the cursor arithmetic that the owner uses.
 */
static void test_elapsed_cursor(void)
{
    breath_history_t h;
    breath_point_t p;

    breath_history_init(&h);
    CHECK(breath_history_elapsed(&h, 0u) == 1u); /* The first point is uptime second 0. */
    p = point(0);
    breath_history_push(&h, &p);
    CHECK(breath_history_elapsed(&h, 0u) == 0u);
    CHECK(breath_history_elapsed(&h, 1u) == 1u);
    p = point(7);
    breath_history_push(&h, &p);
    CHECK(breath_history_elapsed(&h, 10u) == 3u);
    CHECK(breath_history_elapsed(&h, 7u) == 0u);
    CHECK(breath_history_elapsed(&h, 6u) == 0u);
    CHECK(breath_history_elapsed(NULL, 5u) == 0u);
}

int main(void)
{
    RUN(test_gaps_and_cursor);
    RUN(test_capacity_and_lost);
    RUN(test_elapsed_cursor);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
