#include "framework/watchdog.h"
/* load_task.c - 慢速外设/系统服务任务（10ms 状态机）
 *
 * 单线程负责 SD3078、SC7A20、NVM 的实际 I2C 提交：
 *  - 10ms：处理 RTC/后备电池 pending（无请求时不访问I2C）；
 *  - 200ms：普通SC7A20 5Hz；水平仪运行40ms LOAD/50Hz传感器；
 *  - 500ms：SD3078 Time Load、NVM dirty 合并写；
 *  - 60s：SD3078 Temp/VBAT Load + MS621FE Auto充电策略复核。
 * 各外设具体Load顺序/分频放在对应algo；task只提供调度节拍。
 */
#include "applications.h"
#include "framework/mcu_adc.h"
#include "at32f423_wk_config.h"

/* 只由load_task访问ADC1；菜单/UI仅通过RAM镜像请求/读取。
 * 内部基准典型1.20V，温度25°C典型1.29V/斜率-4.26mV/°C。
 * VDDA与VCC同轨时近似显示VCC，绝对温度需单点校准。 */
static volatile uint8_t s_mcu_adc_active;
static volatile uint8_t s_mcu_adc_valid;
static volatile uint8_t s_mcu_adc_busy; /* PM需要等待正在进行的ADC采样完全关断 */
static volatile uint16_t s_mcu_adc_vcc_mv;
static volatile int16_t s_mcu_adc_temp_dC;
static uint32_t s_mcu_adc_last_tick;

void mcu_adc_set_active(uint8_t active)
{
    uint8_t on = active ? 1U : 0U;
    taskENTER_CRITICAL();
    if (on && !s_mcu_adc_active) {
        s_mcu_adc_last_tick = 0U; /* 首次进入信息页立即采样 */
        s_mcu_adc_valid = 0U;
    }
    s_mcu_adc_active = on;
    taskEXIT_CRITICAL();
}

uint8_t mcu_adc_is_busy(void)
{
    return s_mcu_adc_busy;
}

uint8_t mcu_adc_read_cached(uint16_t *vcc_mv, int16_t *temp_dC)
{
    uint8_t valid;
    taskENTER_CRITICAL();
    valid = s_mcu_adc_valid;
    if (vcc_mv) *vcc_mv = s_mcu_adc_vcc_mv;
    if (temp_dC) *temp_dC = s_mcu_adc_temp_dC;
    taskEXIT_CRITICAL();
    return valid;
}

static uint8_t mcu_adc_wait_ready(void)
{
    uint32_t timeout = 100000U;
    while (adc_flag_get(ADC1, ADC_RDY_FLAG) == RESET)
        if (--timeout == 0U) return 0U;
    return 1U;
}

static uint8_t mcu_adc_read_one(adc_channel_select_type channel, uint16_t *raw)
{
    uint32_t timeout = 100000U;
    adc_ordinary_channel_set(ADC1, channel, 1U, ADC_SAMPLETIME_92_5);
    adc_flag_clear(ADC1, ADC_OCCE_FLAG);
    adc_ordinary_software_trigger_enable(ADC1, TRUE);
    while (adc_flag_get(ADC1, ADC_OCCE_FLAG) == RESET)
        if (--timeout == 0U) return 0U;
    *raw = adc_ordinary_conversion_data_get(ADC1);
    return 1U;
}

/* 单次上电→校准→两通道顺序读取→关闭模拟电路与ADC1时钟。
 * 包括失败分支的ADCEN/ITSRVEN关断，保证DeepSleep不多耗电。 */
static uint8_t mcu_adc_sample_once(uint16_t *vcc_mv, int16_t *temp_dC)
{
    adc_common_config_type common;
    adc_base_config_type base;
    uint16_t ref_raw, temp_raw;
    uint32_t limit;
    uint8_t ok = 0U;
    crm_periph_clock_enable(CRM_ADC1_PERIPH_CLOCK, TRUE);
    adc_reset();
    crm_adc_clock_select(CRM_ADC_CLOCK_SOURCE_HCLK);
    adc_common_default_para_init(&common);
    common.div = ADC_HCLK_DIV_15;
    common.tempervintrv_state = TRUE;
    adc_common_config(&common);
    adc_base_default_para_init(&base);
    base.sequence_mode = FALSE;
    base.repeat_mode = FALSE;
    base.data_align = ADC_RIGHT_ALIGNMENT;
    base.ordinary_channel_length = 1U;
    adc_base_config(ADC1, &base);
    adc_resolution_set(ADC1, ADC_RESOLUTION_12B);
    adc_ordinary_conversion_trigger_set(ADC1, ADC_ORDINARY_TRIG_SOFTWARE,
                                        ADC_ORDINARY_TRIG_EDGE_NONE);
    adc_enable(ADC1, TRUE);

    /* 温度传感器启动最长100us；2个tick避免不足。 */
    vTaskDelay(pdMS_TO_TICKS(2) + 1U);
    if (!mcu_adc_wait_ready()) goto cleanup;
    adc_calibration_init(ADC1);
    limit = 100000U;
    while (adc_calibration_init_status_get(ADC1))
        if (--limit == 0U) goto cleanup;
    adc_calibration_start(ADC1);
    limit = 100000U;
    while (adc_calibration_status_get(ADC1))
        if (--limit == 0U) goto cleanup;
    if (!mcu_adc_read_one(ADC_CHANNEL_17, &ref_raw) || ref_raw < 100U) goto cleanup;
    if (!mcu_adc_read_one(ADC_CHANNEL_16, &temp_raw)) goto cleanup;

    {
        float vd = (4095.0f * 1200.0f) / (float)ref_raw;
        float vts = ((float)temp_raw * vd) / 4095.0f;
        float temp = (25.0f + (1290.0f - vts) / -4.26f) * 10.0f;
        if (vd < 1600.0f || vd > 3600.0f ||
            temp < -1000.0f || temp > 1500.0f) goto cleanup;
        *vcc_mv = (uint16_t)(vd + 0.5f);
        *temp_dC = (int16_t)(temp + (temp >= 0 ? 0.5f : -0.5f));
        ok = 1U;
    }
cleanup:
    adc_enable(ADC1, FALSE);
    common.tempervintrv_state = FALSE;
    adc_common_config(&common);
    crm_periph_clock_enable(CRM_ADC1_PERIPH_CLOCK, FALSE);
    return ok;
}


/* 延迟复位（实现在 functions/reset.c，声明在 functions/functions.h）。
 * 这里只做前置声明，不包含 functions.h：后者为 UI 头（lvgl.h + menu.h），
 * 而本文件属于 Tasks 组、不应耦合 UI 层。
 * 调用语义：负载任务每 500ms 调用一次；函数内部先判 pending 与 NVM 干净，
 * 仅当 UI 侧 action_reset_now() 置过 pending 时才真正 nvic_system_reset()，
 * 因此周期调用是幂等且安全的。 */
void action_reset_process(void);

/* SD3078 不再维护 initialized flag；应用层只根据每次 API 的 i2c_status_type
 * 决定是否继续使用/重试初始化。 */
static i2c_status_type s_sd3078_status = I2C_ERR_INTERRUPT;
static uint8_t s_nvm_ready;

static void sd3078_try_init(void)
{
    i2c_status_type st;

    if (s_sd3078_status == I2C_OK) return;

    s_sd3078_status = SD3078_Init();
    if (s_sd3078_status != I2C_OK) return;

    /* NVM 依赖 SD3078 Backup RAM，因此只在 RTC 驱动已可靠在线后初始化。 */
    if (!s_nvm_ready) {
        st = nvm_init();
        if (st != I2C_OK) {
            s_sd3078_status = st;
            return;
        }
        s_nvm_ready = 1U;

        /* 持久化校准值在业务算法开始前装入各自驱动。 */
        SW6306_SetBattRShunt(nvm_get_shunt_mohm());
        SC7A20_SetXCalibration(nvm_get_sc7a20_x_zero_raw(),
                               nvm_get_sc7a20_x_slope_mg_per_lsb());
        SC7A20_SetYCalibration(nvm_get_sc7a20_y_zero_raw(),
                               nvm_get_sc7a20_y_slope_mg_per_lsb());
        SC7A20_SetZCalibration(nvm_get_sc7a20_z_zero_raw(),
                               nvm_get_sc7a20_z_slope_mg_per_lsb());
    }

    /* SD3078_Init会把充电寄存器恢复为关闭；algo重新装载持久化模式。
     * 初始化后立即走一次全量Load，保证Auto充电第一次判定就使用fresh Temp/VBAT。 */
    SD3078_AlgoInit();
    s_sd3078_status = SD3078_AlgoLoadAll();
}

#include "framework/app_time.h"

void load_task(void *pvParameters)
{
    (void)pvParameters;
    TickType_t fast = xTaskGetTickCount(), retry = fast, slow = fast + pdMS_TO_TICKS(60000);
    uint8_t retry_time_only = 0U;
    uint8_t meter_busy = 0U;
    for (;;) {
        Watchdog_StartService(WD_LOAD);
        if (pm_worker_gated(PM_RTC)) {
            fast = retry = xTaskGetTickCount();
            slow = fast + pdMS_TO_TICKS(60000);
            Watchdog_Report(WD_LOAD);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        uint32_t gen = pm_refresh_pending(PM_RTC);
        uint8_t was_online = s_sd3078_status == I2C_OK;
        /* Allow A2 removal to settle before probing an offline RTC. */
        uint8_t busy = WLED_AlgoMeterBusy();
        if (meter_busy && !busy && s_sd3078_status != I2C_OK)
            retry = xTaskGetTickCount() + pdMS_TO_TICKS(500);
        meter_busy = busy;
        if (s_sd3078_status != I2C_OK && (int32_t)(xTaskGetTickCount() - retry) >= 0) {
            if (retry_time_only) {
                s_sd3078_status = SD3078_AlgoLoadFast();
                if (s_sd3078_status == I2C_OK) {
                    retry_time_only = 0U;
                    fast = xTaskGetTickCount() + pdMS_TO_TICKS(500);
                    slow = xTaskGetTickCount();
                }
            } else {
                Watchdog_EnterInit(WD_LOAD);
                sd3078_try_init();
                Watchdog_LeaveInit(WD_LOAD);
            }
            retry = xTaskGetTickCount() + pdMS_TO_TICKS(busy ? 5000U : 1000U);
        }
        /* 仅Status/System页请求，每秒最多一次；测量完成立刻掉电。 */
        if (s_mcu_adc_active &&
            (s_mcu_adc_last_tick == 0U ||
             (uint32_t)(xTaskGetTickCount() - s_mcu_adc_last_tick) >= pdMS_TO_TICKS(1000))) {
            uint16_t vcc;
            int16_t temp;
            /* 与睡眠门控竞态必须在临界区中决策/宣告busy。
             * PM断言门控后不会再开启新的ADC采样。 */
            taskENTER_CRITICAL();
            if (pm_api_sleep_gate_get()) {
                taskEXIT_CRITICAL();
                continue;
            }
            s_mcu_adc_busy = 1U;
            taskEXIT_CRITICAL();
            s_mcu_adc_last_tick = xTaskGetTickCount();
            if (mcu_adc_sample_once(&vcc, &temp)) {
                taskENTER_CRITICAL();
                s_mcu_adc_vcc_mv = vcc;
                s_mcu_adc_temp_dC = temp;
                s_mcu_adc_valid = 1U;
                taskEXIT_CRITICAL();
            } else {
                s_mcu_adc_valid = 0U;
            }
            s_mcu_adc_busy = 0U; /* 此时ADCEN、内部传感器和时钟均已关闭 */
        }

        /* SD3078 快速服务：没有 pending 时只检查 RAM flag，不访问 I2C。 */
        if (s_sd3078_status == I2C_OK) {
            i2c_status_type st = SD3078_AlgoProcessFast();
            if (st != I2C_OK) s_sd3078_status = st;
        }

        if (gen) {
            if (s_sd3078_status == I2C_OK) s_sd3078_status = SD3078_AlgoLoadAll();
            pm_refresh_done(PM_RTC, gen, s_sd3078_status == I2C_OK);
        }
        if (app_due(&fast, pdMS_TO_TICKS(500))) {
            if (s_sd3078_status == I2C_OK) {
                s_sd3078_status = SD3078_AlgoLoadFast();
                /* A failed time read does not invalidate RTC configuration. */
                retry_time_only = s_sd3078_status != I2C_OK;
            }
            if (s_sd3078_status == I2C_OK && s_nvm_ready && nvm_is_dirty())
                s_sd3078_status = nvm_process();
            if (s_nvm_ready) action_reset_process();
        }
        if (app_due(&slow, pdMS_TO_TICKS(60000)) && s_sd3078_status == I2C_OK)
            s_sd3078_status = SD3078_AlgoLoadSlow();
        if (was_online && s_sd3078_status != I2C_OK)
            retry = xTaskGetTickCount() + pdMS_TO_TICKS(busy ? 5000U : 1000U);
        Watchdog_Report(WD_LOAD);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
