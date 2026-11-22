/** Host stub of queue.h: a fixed in-memory ring of one item size. */
#pragma once
#include <stddef.h>
#include "FreeRTOS.h"
typedef struct fake_queue *QueueHandle_t;
QueueHandle_t xQueueCreate(unsigned depth, unsigned item_size);
int xQueueSend(QueueHandle_t q, const void *item, uint32_t wait);
int xQueueReceive(QueueHandle_t q, void *item, uint32_t wait);
