/** Host stub of task.h: records the worker entry so the test can run it synchronously. */
#pragma once
#include "FreeRTOS.h"
typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *arg);
int xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, unsigned prio, TaskHandle_t *out);
void vTaskDelay(uint32_t ticks);
void vTaskDelete(TaskHandle_t task);
/** Runs the recorded worker once; the worker drains the queue and returns when it is empty. */
void fake_run_worker(void);
