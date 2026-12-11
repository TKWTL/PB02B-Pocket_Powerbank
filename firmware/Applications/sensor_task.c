#include "framework/watchdog.h"
#include "applications.h"
#include "framework/app_time.h"

void sensor_task(void *argument)
{
    (void)argument;
    TickType_t sample = xTaskGetTickCount(), temp = sample, retry = sample;
    uint8_t mode = 0xff;
    SC7A20_AlgoInit();
    for (;;) {
        Watchdog_StartService(WD_SENSOR);
        if (pm_worker_gated(PM_SENSOR)) {
            sample = temp = retry = xTaskGetTickCount();
            mode = 0xff;
        } else {
            uint32_t gen = pm_refresh_pending(PM_SENSOR);
            if (!SC7A20_IsInitialized() && app_due(&retry, pdMS_TO_TICKS(1000))) {
                Watchdog_EnterInit(WD_SENSOR);
                SC7A20_Init();
                Watchdog_LeaveInit(WD_SENSOR);
                mode = 0xff;
            }
            uint32_t accel_before = SC7A20_AccelReadSequence();
            uint32_t temp_before = SC7A20_TempReadSequence();
            if (SC7A20_IsInitialized()) {
                uint8_t active = SC7A20_AlgoLevelerActive();
                if (mode != active) {
                    SC7A20_SetODR(active ? SC7A20_ODR_50HZ : SC7A20_DEFAULT_ODR);
                    if (SC7A20_GetODR() == (active ? SC7A20_ODR_50HZ : SC7A20_DEFAULT_ODR))
                        mode = active;
                    sample = xTaskGetTickCount();
                }
                if (app_due(&sample, pdMS_TO_TICKS(active ? 40 : 200)) || gen)
                    SC7A20_AlgoLoadSample();
                if (app_due(&temp, pdMS_TO_TICKS(2000)) || gen) SC7A20_TempLoad();
            }
            if (gen) pm_refresh_done(PM_SENSOR, gen, SC7A20_IsInitialized() &&
                accel_before != SC7A20_AccelReadSequence() && temp_before != SC7A20_TempReadSequence());
        }
        Watchdog_Report(WD_SENSOR);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
