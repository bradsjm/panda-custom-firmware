/**
 * Pure one-second graph ring of the Breath heater. Slice A provides the working bounded ring, which has no hardware
 * dependency; later slices feed it from the owner pass.
 * Owner: Breath product, Slice C. Contract: system contract 8 "Graph contract" and 10.2.
 */
#include <string.h>

#include "breath_history.h"

void breath_history_init(breath_history_t *history)
{
    if (history != NULL) {
        memset(history, 0, sizeof(*history));
    }
}

void breath_history_push(breath_history_t *history, const breath_point_t *point)
{
    if (history == NULL || point == NULL) {
        return;
    }
    if (history->count < BREATH_HISTORY_CAPACITY) {
        history->points[(history->head + history->count) % BREATH_HISTORY_CAPACITY] = *point;
        history->count++;
    } else {
        history->points[history->head] = *point;
        history->head = (history->head + 1u) % BREATH_HISTORY_CAPACITY;
    }
    history->last_seq = point->s;
}

uint32_t breath_history_get(const breath_history_t *history, uint32_t after, uint32_t limit,
                            breath_history_page_t *page)
{
    uint32_t copied = 0;
    uint32_t i;

    if (history == NULL || page == NULL) {
        return 0;
    }
    page->boot_id = 0;
    page->next = after;
    page->lost = false;
    page->count = 0;
    if (limit > sizeof(page->points) / sizeof(page->points[0])) {
        limit = sizeof(page->points) / sizeof(page->points[0]);
    }
    for (i = 0; i < history->count && copied < limit; i++) {
        const breath_point_t *p = &history->points[(history->head + i) % BREATH_HISTORY_CAPACITY];
        if (p->s > after) {
            page->points[copied++] = *p;
            page->next = p->s + 1u;
        }
    }
    page->count = copied;
    return copied;
}

bool breath_history_latest(const breath_history_t *history, breath_point_t *out)
{
    if (history == NULL || out == NULL || history->count == 0) {
        return false;
    }
    *out = history->points[(history->head + history->count - 1u) % BREATH_HISTORY_CAPACITY];
    return true;
}
