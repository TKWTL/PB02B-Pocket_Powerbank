#include "framework/watchdog.h"
#include "applications.h"

#include "framework/pm_controller.h"
#include "framework/pm_device.h"
#include "framework/mcu_adc.h"
#include "freertos_app.h"   /* mutex_i2c_handle / mutex_gspi_handle：睡眠总线门控 */

static pm_controller_t s_pm_ctrl;
static uint8_t s_pm_ready;
static volatile uint8_t s_pm_refresh_req;
static volatile uint8_t s_pm_block_mask;
static volatile uint8_t s_transport_req;
static volatile uint32_t s_last_sleep_seconds;
static uint32_t s_sleep_rtc_stamp;
static uint8_t s_sleep_rtc_valid;

/* 数据刷新请求（EXINT 置位，load_task 消费）与唤醒数据就绪门闩 */
static volatile uint8_t s_data_refresh_req, s_refresh_failed, s_quiet;
static volatile uint32_t s_generation;
static volatile uint8_t s_wake_data_ready = 1;   /* 默认就绪（RUN 态无需预取） */

/* 睡眠总线门控：1=睡眠准备/深睡中，load 类任务停止发起总线读写 */
static volatile uint8_t s_pm_sleep_gate;

/** 唤醒后按键不响应静默计数 (~100ms) */
static uint8_t s_wk_btn;

void pm_api_refresh_idle(void)
{
    if (s_transport_req == 0U) s_pm_refresh_req = 1U;
}

void pm_api_enter_transport_mode(void)
{
    taskENTER_CRITICAL();
    s_transport_req = 1U;
    s_pm_refresh_req = 0U;
    s_pm_block_mask = 0U;
    taskEXIT_CRITICAL();
}

uint8_t pm_api_transport_mode_requested(void)
{
    return s_transport_req;
}

void pm_api_cancel_transport_mode(void)
{
    taskENTER_CRITICAL();
    s_transport_req = 0U;
    s_pm_refresh_req = 1U; /* 下一轮重建正常RUN倒计时 */
    taskEXIT_CRITICAL();
}

uint32_t pm_api_get_last_sleep_seconds(void)
{
    return s_last_sleep_seconds;
}

void pm_api_force_sleep(void)
{
    /* 手动休眠：立即进入休眠流程。
     * 关键点：先丢弃 indev/按键暂存的刷新请求，否则状态机会被拉回 RUN。 */
    taskENTER_CRITICAL();
    s_pm_refresh_req = 0;                    /* 丢弃暂存刷新请求 */
    pm_sleep_timer_force_expire();           /* 定时器立即到期 */
    pm_controller_mark_ui_active(&s_pm_ctrl, 0); /* 标记 UI 不活跃，状态机随即离开 RUN */
    taskEXIT_CRITICAL();
}

void pm_api_set_sleep_timeout(int timeout_sec)
{
    /* 0 = 关闭自动休眠（停止倒计时，永久不休眠）；>0 = 设定超时秒数 */
    if (timeout_sec <= 0) {
        pm_sleep_timer_disable();
    } else {
        pm_sleep_timer_set((uint32_t)timeout_sec * 1000UL);
    }
}

void pm_api_set_sleep_block(uint8_t mask, uint8_t enable)
{
    taskENTER_CRITICAL();
    if (enable == 0U) {
        s_pm_block_mask &= (uint8_t)(~mask);
    } else if (!s_transport_req) {
        s_pm_block_mask |= mask;
    }
    taskEXIT_CRITICAL();
}

uint8_t pm_api_ui_should_block(void)
{
    /* 只按"系统是否还没回到 RUN"阻塞 UI（快速唤醒）。
     * 数据新鲜度不再挡画面：唤醒时先用最后一帧亮屏，随后由状态定时器用新值重绘。
     * 数据显示会晚约一个预取周期；这段足够短，不额外做降亮度提示。 */
    return (s_transport_req != 0U) ||
           pm_controller_is_ui_blocked(&s_pm_ctrl);
}

uint8_t pm_api_is_sleeping(void)
{
    /* state != RUN 即认为系统处于休眠中 */
    return pm_controller_is_ui_blocked(&s_pm_ctrl);
}

static volatile uint8_t s_unstable_wake;

void pm_api_set_unstable_wake(uint8_t unstable)
{
    s_unstable_wake = unstable;
}

uint8_t pm_api_is_unstable_wake(void)
{
    return s_unstable_wake;
}

uint8_t pm_api_get_block_mask(void)
{
    return s_pm_block_mask;
}

void pm_api_request_data_refresh(void)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    if (++s_generation == 0U) ++s_generation;
    s_refresh_failed = 0;
    s_data_refresh_req = PM_ALL;
    __set_PRIMASK(mask);
}

/* LCD 显示输出门闩：睡前置 1（面板已 DISPOFF），ui_task 首帧写完后发 DISPON 再清 0 */
static volatile uint8_t s_lcd_blank;

void pm_api_lcd_blank_set(uint8_t on)
{
    s_lcd_blank = on;
}

uint8_t pm_api_lcd_blank_get(void)
{
    return s_lcd_blank;
}

uint32_t pm_refresh_pending(uint8_t device)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    uint32_t generation = (s_data_refresh_req & device) ? s_generation : 0U;
    __set_PRIMASK(mask);
    return generation;
}

void pm_refresh_done(uint8_t device, uint32_t generation, uint8_t ok)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    if (generation == s_generation && (device & s_data_refresh_req)) {
        if (!ok) s_refresh_failed |= device;
        s_data_refresh_req &= ~device;
        if (!s_data_refresh_req) s_wake_data_ready = 1U;
    }
    __set_PRIMASK(mask);
}

uint8_t pm_refresh_failed(void) { return s_refresh_failed; }

int pm_worker_gated(uint8_t device)
{
    taskENTER_CRITICAL();
    int gated = s_pm_sleep_gate;
    if (gated) s_quiet |= device;
    taskEXIT_CRITICAL();
    return gated;
}

void pm_api_mark_wake_data_stale(void)
{
    s_wake_data_ready = 0;
    pm_api_request_data_refresh();
}

uint8_t pm_api_wake_data_ready(void)
{
    return s_wake_data_ready;
}

void pm_api_sleep_gate_set(uint8_t on)
{
    taskENTER_CRITICAL();
    if (!s_pm_sleep_gate || !on) s_quiet = 0;
    s_pm_sleep_gate = on;
    taskEXIT_CRITICAL();
}

uint8_t pm_api_sleep_gate_get(void)
{
    return s_pm_sleep_gate;
}

static uint8_t pm_rtc_stamp_seconds(uint32_t *stamp)
{
    static const uint8_t mdays[12] = { 31U,28U,31U,30U,31U,30U,31U,31U,30U,31U,30U,31U };
    uint32_t days;
    uint8_t y, m, d, hh, mm, ss, i;

    if (!stamp || SD3078_TimeLoad() != I2C_OK) return 0U;

    y = SD3078_ReadYear();
    m = SD3078_ReadMonth();
    d = SD3078_ReadDay();
    hh = SD3078_ReadHour();
    mm = SD3078_ReadMin();
    ss = SD3078_ReadSec();
    if (m < 1U || m > 12U || d < 1U || d > 31U ||
        hh > 23U || mm > 59U || ss > 59U) return 0U;

    /* 2000..2099：00年为闰年；uint32秒数可覆盖整个本RTC使用范围。 */
    days = (uint32_t)y * 365UL + (uint32_t)(y + 3U) / 4UL;
    for (i = 1U; i < m; i++) {
        days += mdays[i - 1U];
        if (i == 2U && (y & 3U) == 0U) days++;
    }
    days += (uint32_t)(d - 1U);
    *stamp = days * 86400UL + (uint32_t)hh * 3600UL +
             (uint32_t)mm * 60UL + ss;
    return 1U;
}

/* 所有总线互斥锁空闲？（非阻塞获取成功即空闲，获取后立即释放，不改变状态） */
uint8_t pm_api_bus_locks_idle(void)
{
    /* load_task的ADC并不占用I2C/SPI互斥锁，也必须先完成再关时钟。 */
    if (s_pm_sleep_gate && s_quiet != (PM_ALL | PM_UI)) return 0U;
    if (mcu_adc_is_busy()) return 0U;
    if (mutex_i2c_handle != NULL && xSemaphoreTake(mutex_i2c_handle, 0) != pdTRUE) {
        return 0;   /* I2C 忙：有任务正在读写 */
    }
    if (mutex_i2c_handle != NULL) {
        xSemaphoreGive(mutex_i2c_handle);
    }
    if (mutex_gspi_handle != NULL && xSemaphoreTake(mutex_gspi_handle, 0) != pdTRUE) {
        return 0;   /* SPI 显示忙 */
    }
    if (mutex_gspi_handle != NULL) {
        xSemaphoreGive(mutex_gspi_handle);
    }
    return 1;
}

void pm_drain_nvm(void)
{
    TickType_t start = xTaskGetTickCount();
    while (nvm_is_dirty() && xTaskGetTickCount() - start < pdMS_TO_TICKS(600))
        vTaskDelay(pdMS_TO_TICKS(10));
}

static void pm_enter_deep_sleep(void)
{
    /* 用SD3078记录实际休眠起点；唤醒后用同一RTC算DeepSleep经过时长。
     * RTC无效时保持0，不触发“唤醒回主页”。 */
    s_last_sleep_seconds = 0U;
    s_sleep_rtc_valid = pm_rtc_stamp_seconds(&s_sleep_rtc_stamp);

    /* Bus gate + drain already ran BEFORE pm_device_suspend_all().
     * Leave it set across WFI and until pm_device_resume_all(). */

    /* 设备层完成AT32时钟/中断/WFI及唤醒恢复后，才能访问RTC。 */
    pm_device_enter_deepsleep();

    /* 恢复I2C时钟后立即读取RTC，计算真正DeepSleep持续时间。 */
    if (s_sleep_rtc_valid != 0U) {
        uint32_t wake_stamp;
        if (pm_rtc_stamp_seconds(&wake_stamp) != 0U && wake_stamp >= s_sleep_rtc_stamp) {
            s_last_sleep_seconds = wake_stamp - s_sleep_rtc_stamp;
        }
    }

    /* 唤醒数据预取门：置数据未就绪 → ui_task 保持阻塞，
     * 直到 load_task 检测到刷新请求完成一轮完整读取（先查后显） */
    pm_api_mark_wake_data_stale();

    /* ⑥ 设置唤醒静默期：刚唤醒时不响应按键，避免误操作 */
    s_wk_btn = 2;   /* ~100ms (2×50ms) */
    pm_api_set_unstable_wake(1);

    /* Gate remains asserted: pm_controller RUN transition first restores
     * sensor/SW6306 state, then releases normal load-task I2C traffic. */
}

static void pm_enter_standby(void)
{
    if (!Watchdog_PM_Begin()) return;
    vTaskSuspendAll();
    I2C_Suspend();
    Watchdog_PM_Checkpoint(9);

    /* 由AT32 MCU设备配置PB0/PB1/PA0与Standby唤醒脚。 */
    pm_device_enter_standby();
}

static void pm_task_init_once(void)
{
    if (s_pm_ready != 0) {
        return;
    }

    pm_controller_init(&s_pm_ctrl, 30000);
    pm_controller_mark_ui_active(&s_pm_ctrl, 1);
    pm_device_register_all();

    s_pm_ready = 1;
}

void powerdown_task(void *pvParameters)
{
    pm_power_state_t state;
    uint8_t sleep_blocked = 0;

    (void)pvParameters;
    pm_task_init_once();

    while (1) {
        Watchdog_StartService(WD_PM);
        if (s_transport_req != 0U) {
            /* 显式运输请求优先于所有常亮/活动条件，不允许负载重新阻止Standby。 */
            s_pm_refresh_req = 0U;
            s_pm_block_mask = 0U;
            sleep_blocked = 0U;
            pm_controller_force_standby(&s_pm_ctrl, 1U);
            pm_controller_mark_ui_active(&s_pm_ctrl, 0U);
        } else if (s_pm_refresh_req != 0U) {
            pm_controller_refresh_idle(&s_pm_ctrl);
            s_pm_refresh_req = 0U;
        }

        if (s_transport_req == 0U && s_pm_block_mask != 0U) {
            if (sleep_blocked == 0) {
                pm_controller_pause_idle(&s_pm_ctrl);
                sleep_blocked = 1;
            }
            pm_controller_notify_wake(&s_pm_ctrl);
        } else if (s_transport_req == 0U && sleep_blocked != 0U) {
            pm_controller_resume_idle(&s_pm_ctrl);
            /* A special mode may start with almost zero idle time left.
             * Always grant the full configured countdown on release. */
            pm_controller_refresh_idle(&s_pm_ctrl);
            sleep_blocked = 0;
        }

        /* 空闲超时：清除 UI 活跃标志，允许状态机离开 RUN。
         * expired() 已内含短路：停止倒计时→0（不休眠）、立刻休眠→1。 */
        if (s_pm_refresh_req == 0 && pm_sleep_timer_expired() != 0) {
            pm_controller_mark_ui_active(&s_pm_ctrl, 0);
        }

        /* 唤醒静默期：递减计数器 */
        if (s_wk_btn > 0 && --s_wk_btn == 0) {
            pm_api_set_unstable_wake(0);  /* ~100ms 后恢复按键响应 */
        }

        state = pm_controller_step(&s_pm_ctrl);

        Watchdog_Report(WD_PM);
        switch (state) {
        case PM_STATE_RUN:
            vTaskDelay(pdMS_TO_TICKS(50));
            break;
        case PM_STATE_UI_OFF:
            /* 新一轮熄屏周期尚未真正进入DeepSleep，先清掉上一轮的RTC睡眠时长。
             * 若在UI_OFF/SLEEP_PREPARE阶段就被唤醒，锁屏逻辑因此不会误用旧值。 */
            s_last_sleep_seconds = 0U;
            vTaskDelay(pdMS_TO_TICKS(100));
            break;
        case PM_STATE_SLEEP_PREPARE:
            vTaskDelay(pdMS_TO_TICKS(20));
            break;
        case PM_STATE_DEEPSLEEP:
            pm_sleep_timer_clear_force();   /* 进入休眠分支后无条件清除立刻休眠标志 */
            pm_enter_deep_sleep();
            /* A WFI wake may arrive without a pending idle refresh.
             * Renew the timer to prevent sleep/wake loops with stale expiry. */
            pm_controller_refresh_idle(&s_pm_ctrl);
            vTaskDelay(pdMS_TO_TICKS(10));
            break;
        case PM_STATE_SLEEP_PENDING:
            vTaskDelay(pdMS_TO_TICKS(30));
            break;
        case PM_STATE_STANDBY:
            pm_sleep_timer_clear_force();   /* 进入休眠分支后无条件清除立刻休眠标志 */
            pm_enter_standby();
            vTaskDelay(pdMS_TO_TICKS(200));
            break;
        default:
            vTaskDelay(pdMS_TO_TICKS(50));
            break;
        }
    }
}
