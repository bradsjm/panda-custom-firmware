/** Host stub of FreeRTOS.h: constants and the delay macro of the single-threaded store simulator. */
#pragma once
#include <stdint.h>
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdFAIL 0
#define portMAX_DELAY 0xffffffffu
#define pdMS_TO_TICKS(ms) ((uint32_t)(ms))
