#pragma once
#include "FreeRTOS.h"
#include "task.h"

/* 32-bit tick; periods are shorter than half the wrap interval. */
static inline int app_due(TickType_t *deadline, TickType_t period)
{
    TickType_t now = xTaskGetTickCount();
    if ((int32_t)(now - *deadline) < 0) return 0;
    *deadline += period;
    if ((int32_t)(now - *deadline) >= 0) *deadline = now + period;
    return 1;
}
