#include "framework/watchdog.h"
#include "applications.h"
#include "freertos_app.h"
#include "framework/app_time.h"


static StaticSemaphore_t command_storage;
static SemaphoreHandle_t command_event;

void SW6306_TaskRequestService(void)
{
    if (command_event) xSemaphoreGive(command_event);
}

static void sw6306_update_sleep_block(void)
{
    uint8_t port_on;
    uint8_t bus_active;

    /* A low-current idle load must not put the MCU/SW6306 to sleep. */
    pm_api_set_sleep_block(PM_BLOCK_LOW_CURRENT,
        SW6306_AlgoGetSpecialMode() == SW6306_SPECIAL_LOW_CURRENT);

    /* C1/A1是实际USB口；A2专用于WLED计量，工作时也需保持RUN。 */
    port_on = (SW6306_IsPortC1ON() != 0 || SW6306_IsPortA1ON() != 0 ||
               SW6306_IsPortA2ON() != 0) ? 1 : 0;
    /* 总线有压且有电流 = 充电/放电活跃，不依赖端口 ON 位（防端口位漏检误入睡） */
    bus_active = (SW6306_ReadVBUS() > 4000 && SW6306_ReadIBUS() > 50) ? 1 : 0;

    /* 端口一旦打开就持续保持RUN，避免无负载30s休眠时LPSet改变通路。
     * 空载由 MCU 计时移除输出口；没有输出口时仍允许30s后睡眠。 */
    if (port_on != 0 || bus_active != 0) {
        pm_api_set_sleep_block(PM_BLOCK_SW6306_LOAD, 1);
        pm_api_refresh_idle();
    } else {
        pm_api_set_sleep_block(PM_BLOCK_SW6306_LOAD, 0);
    }
}

void sw6306_task(void *pvParameters)
{
    (void)pvParameters;
    uint8_t dbg_idx = 0U;
    TickType_t sample = xTaskGetTickCount(), retry = sample, status = sample;

    TickType_t sw6306_wake_settle_deadline = 0;
    uint8_t was_gated = 0, settling = 0;
    uint32_t serviced_generation = 0, adc_before_wake = 0;
    uint8_t need_bus_sample = 1;

    /* 算法层持有Load相位、容量1s分频和业务状态；任务只提供100ms调度节拍。 */
    command_event = xSemaphoreCreateBinaryStatic(&command_storage);
    SW6306_AlgoInit();

    while (1) {
        Watchdog_Report(WD_SW);
        (void)xSemaphoreTake(command_event, pdMS_TO_TICKS(10));
        Watchdog_StartService(WD_SW);
        if (pm_worker_gated(PM_SW)) {
            was_gated = 1;
            sample = retry = status = xTaskGetTickCount();
            continue;
        }
        uint32_t gen = pm_refresh_pending(PM_SW);
        if (was_gated) {
            was_gated = 0;
            settling = 1;
            sw6306_wake_settle_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(100);
            serviced_generation = 0;
            need_bus_sample = 1;
            adc_before_wake = SW6306_BusADCSequence();
        }
        if (settling && (int32_t)(xTaskGetTickCount() - sw6306_wake_settle_deadline) >= 0)
            settling = 0;
        if (settling && gen && gen != serviced_generation && SW6306_IsInitialized()) {
            SW6306_StatusLoad();
            SW6306_PortStatusLoad();
            serviced_generation = gen;
        }
        uint8_t periodic = SW6306_IsInitialized() && app_due(&sample, pdMS_TO_TICKS(100));
        if (periodic) SW6306_AlgoLoadStep(!settling);
        if (need_bus_sample && SW6306_BusADCSequence() != adc_before_wake) need_bus_sample = 0;
        SW6306_AlgoService(periodic, !settling && !need_bus_sample);
        SW6306_AlgoProcessCommands();
        if (!SW6306_IsInitialized() && app_due(&retry, pdMS_TO_TICKS(1000))) {
            USART_Printf("[SW6306] Re-Inited.\n");
            SW6306_AlgoInvalidateDischargeSession();
            Watchdog_EnterInit(WD_SW);
            SW6306_ForceOff();
            SW6306_Init();
            /* 关闭外部系统电流补算（0xA4 EXTSYS 区）。
             * 那是旧版硬件的方案：控制电路（含 WLED Boost）从电池端检流电阻“之后”取电，
             * 检流电阻读不到这部分电流，只能由 MCU 写寄存器补算，
             * 所以旧代码在这里把方向设成放电、并塞一个固定 10mA。
             * 新版硬件取电点统一移到检流电阻“之前”，WLED 电流天然流经检流电阻、
             * 由芯片内部库仑计统计（旧版实测：假插入亮灯时 BatCap 会下降）。
             * 因此这里必须保持关闭，否则同一份电流被重复计入两次。
             * SW6306_Iext* 三个 API 保留在驱动里（SW6306 库是面向通用驱动的），仅本应用不再使用。 */
            SW6306_IextEnSet(0);
            if (SW6306_IsInitialized()) {
                SW6306_AlgoOnDriverReinitialized();
            }
            Watchdog_LeaveInit(WD_SW);
        }

        if (gen && !settling) {
            uint32_t adc_seq = SW6306_BusADCSequence();
            uint32_t seq = SW6306_StatusReadSequence();
            uint32_t ports = SW6306_PortReadSequence();
            if (SW6306_IsInitialized()) SW6306_AlgoLoadAll();
            pm_refresh_done(PM_SW, gen, SW6306_BusADCSequence() != adc_seq &&
                            SW6306_StatusReadSequence() != seq &&
                            SW6306_PortReadSequence() != ports && SW6306_IsInitialized() &&
                            SW6306_CapacityLoadOK());
        }
        if (!app_due(&status, pdMS_TO_TICKS(500))) continue;
        sw6306_update_sleep_block();

        if (dbg_idx == 0U) {
            uint32_t mw = ((uint32_t)SW6306_ReadVBUS() * SW6306_ReadIBUS() + 500U) / 1000U;
            USART_Printf("VBUS:%dmV\tIBUS:%dmA\tPBUS:%lu.%03luW\n",
                         SW6306_ReadVBUS(), SW6306_ReadIBUS(),
                         (unsigned long)(mw / 1000U), (unsigned long)(mw % 1000U));
        } else if (dbg_idx == 1U) {
            uint32_t mw = ((uint32_t)SW6306_ReadVBAT() * SW6306_ReadIBAT() + 500U) / 1000U;
            USART_Printf("VBAT:%dmV\tIBAT:%dmA\tPBAT:%lu.%03luW\n",
                         SW6306_ReadVBAT(), SW6306_ReadIBAT(),
                         (unsigned long)(mw / 1000U), (unsigned long)(mw % 1000U));
        } else if (dbg_idx == 2U) {
            float temp = SW6306_ReadTCHIP();
            int32_t t10 = (int32_t)(temp * 10.0f + ((temp >= 0.0f) ? 0.5f : -0.5f));
            uint32_t mag = (uint32_t)((t10 < 0) ? -t10 : t10);
            USART_Printf("TChip:%s%lu.%luC\tBatCap:%d%%\tSleep:%lums\n\n",
                         (t10 < 0) ? "-" : "",
                         (unsigned long)(mag / 10U), (unsigned long)(mag % 10U),
                         SW6306_ReadCapacity(), pm_sleep_timer_left_ms());
        }

        dbg_idx++;
        if (dbg_idx >= 5U) dbg_idx = 0U;
    }
}
