#include "framework/watchdog.h"
#include "framework/app_time.h"
#include "applications.h"

/* ========== 按键活动检测（修复 Release 卡住休眠计时器的问题） ==========
 *
 * 原问题：按键按下→释放后 Key_Scand() 将状态设为 KeyState_Release，
 * 但由于 IO 不再变化，Release 状态永远不会回到 None。
 * key_has_activity() 认为 State != None 即为活跃 → 不断调用
 * pm_api_refresh_idle() → 休眠定时器被持续刷新 → 倒计时卡在 99xx ms。
 *
 * 修复：KeyState_Release 是「已释放」的瞬态，不代表当前有按键活动，
 * 将其排除在活跃判定之外。
 */
static uint8_t key_has_activity(void)
{
    uint8_t i;

    for (i = 0; i < KeyIndex_Max; i++) {
        /* KeyState_Release 是按键弹起后的残留状态，不是持续按键活动，
           不应阻止系统休眠。排除它。 */
        if (KEY_GetState((KeyIndex_t)i) != KeyState_None &&
            KEY_GetState((KeyIndex_t)i) != KeyState_Release) {
            return 1;
        }
        /* 有边沿事件（按下、弹起、长按到达）也算活动 */
        if (Key_EdgeDetect((KeyIndex_t)i) != KeyEdge_Null) {
            return 1;
        }
    }
    return 0;
}

static void wled_service_10ms(void)
{
    uint16_t pwm;
    uint16_t pwm_out;
    wled_port_cmd_t cmd;

    WLED_AlgoTick10ms();

    cmd = WLED_AlgoTakePortCommand();
    if (cmd == WLED_PORT_CMD_A2_INSERT) {
        SW6306_AlgoRequestA2PortEvent(1U);
    } else if (cmd == WLED_PORT_CMD_A2_REMOVE) {
        SW6306_AlgoRequestA2PortEvent(0U);
    }

    if (WLED_AlgoTakePwm(&pwm) != 0U) {
        WLED_SetPwm(pwm);
    }

    pwm_out = WLED_AlgoGetPwm();
    pm_api_set_sleep_block(PM_BLOCK_WLED, (pwm_out != 0U) ? 1U : 0U);
    if (pwm_out != 0U) pm_api_refresh_idle();
}

void button_task(void *pvParameters)
{
    (void)pvParameters;
    TickType_t protection = xTaskGetTickCount() + pdMS_TO_TICKS(500);
    TickType_t last_tick = xTaskGetTickCount();
    WLED_Init();
    WLED_AlgoInit();
    Key_Init();
    for (;;) {
        Watchdog_StartService(WD_BUTTON);
        Key_DebounceService_10ms();
        Key_Scand();

        if (!pm_api_sleep_gate_get()) {
            if (app_due(&protection, pdMS_TO_TICKS(500))) {
                WLED_AlgoUpdate500ms();
            }
            wled_service_10ms();
        }

        /* 唤醒静默期：刚唤醒时不响应按键，避免误操作 */
        if (!pm_api_is_unstable_wake() && key_has_activity()) {
            pm_api_refresh_idle();
        }

        /* Discard missed periods after sleep; never replay old PWM edges. */
        if (xTaskGetTickCount() - last_tick >= pdMS_TO_TICKS(10))
            last_tick = xTaskGetTickCount();
        Watchdog_Report(WD_BUTTON);
        vTaskDelayUntil(&last_tick, pdMS_TO_TICKS(10));
    }
}
