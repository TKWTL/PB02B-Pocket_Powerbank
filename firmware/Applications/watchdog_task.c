#include "applications.h"
#include "framework/watchdog.h"

static volatile UBaseType_t supervisor_stack_free;

void watchdog_task(void *argument)
{
    (void)argument;
    TickType_t next = xTaskGetTickCount();
    unsigned samples = 0;
    Watchdog_Init();
    for (;;) {
        Watchdog_Service();
        if ((samples++ & 127U) == 0U) supervisor_stack_free = uxTaskGetStackHighWaterMark(NULL);
        vTaskDelayUntil(&next, pdMS_TO_TICKS(5));
    }
}
