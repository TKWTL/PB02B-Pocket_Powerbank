/*
 * wled_algo.c - WLED brightness / thermal / metering policy
 *
 * Layering:
 *   UI -> request only
 *   wled_algo -> state / policy, reads SW6306 mirror only
 *   button_task -> PWM writes; SW6306_task -> A2 synthetic port events
 *   drivers -> hardware access only
 */
#include "wled_algo.h"
#include "wled.h"
#include "sw6306.h"
#include "bsp_usart.h"
#include "FreeRTOS.h"
#include "task.h"

/* Temperature derating table (2C steps):
 *   <=0C:25, 30C:19, 40C:16, 60C:0.
 * 60C itself is a hard latched shutdown; the table only shapes the derating. */
static const uint8_t s_limit_table[] = {
     25, 25, 24, 24, 23, 23, 22, 22, 21, 21,
     21, 20, 20, 19, 19, 19, 18, 17, 17, 16,
     16, 14, 13, 11, 10,  8,  7,  5,  4,  2,
      0
};
#define WLED_LIMIT_TABLE_LEN (sizeof(s_limit_table) / sizeof(s_limit_table[0]))
typedef char wled_limit_table_len_check[
    (WLED_LIMIT_TABLE_LEN ==
     (((WLED_NTC_OFF_C - WLED_LIMIT_T_MIN_C) / WLED_LIMIT_STEP_C) + 1)) ? 1 : -1];

static uint8_t s_level;
static uint8_t s_out;
static uint8_t s_limit;
static uint8_t s_protected;
static uint8_t s_cut;

static uint16_t s_pwm;
static uint16_t s_pwm_from;
static uint16_t s_pwm_to;
static uint16_t s_pwm_tick;
static uint8_t s_pwm_dirty;

/* A2独占假插入计量，A1端口命令完全独立。 */
static uint8_t s_fake_a2_owned;
static uint8_t s_a2_pending;       /* 0=空闲 1=等待A2插入 2=等待A2移除 */
static uint8_t s_ports_valid;
static uint32_t s_seen_ports_seq;
static uint16_t s_port_wait_ticks;
static uint16_t s_post_off_ticks;
static wled_port_cmd_t s_port_cmd;

/* Cross-task UI requests. */
static volatile uint8_t s_toggle_request;
static volatile int16_t s_step_request;
static volatile uint8_t s_sos_request; /* 1=start, 2=stop */
static uint8_t s_sos_active;
static uint8_t s_sos_off_tick;
static uint32_t s_sos_elapsed_ms;
static volatile uint8_t s_sos_progress;
#define SOS_TRANSMIT_MS 2700U /* last short pulse ends at unit 27 */
/* Morse ... --- ... with 100ms units. */
static const uint8_t s_sos_pulse_start[] = {0U, 2U, 4U, 8U, 12U, 16U, 22U, 24U, 26U};

/*********************** WLED 亮度映射与温控保护算法开始 ************************/
/* 用户亮度档位 4~25 先做平方映射 PWM=level²，使低亮度端分辨率更细；
 * 实际输出档位再受 NTC 铝壳温度查表限制。NTC>=60°C立即锁存关灯，
 * 降至45°C才允许重新手动开启；SW6306电量为0时同样立即保护关灯。 */
static uint16_t wled_level_to_pwm(uint16_t level)
{
    uint32_t pwm = (uint32_t)level * (uint32_t)level;
    return (pwm > WLED_PWM_MAX) ? WLED_PWM_MAX : (uint16_t)pwm;
}

static uint8_t wled_sw_mirror_valid(void)
{
    if (SW6306_IsInitialized() == 0U) return 0U;
    if (SW6306_ReadVBAT() < 1000U) return 0U;
    return 1U;
}

static uint8_t wled_temp_limit(void)
{
    int32_t idx;

    if (wled_sw_mirror_valid() == 0U) return WLED_LIMIT_SENSOR_FAULT_LV;

    idx = ((int32_t)SW6306_ReadTNTC() - (int32_t)WLED_LIMIT_T_MIN_C) /
          (int32_t)WLED_LIMIT_STEP_C;
    if (idx < 0) idx = 0;
    if (idx > (int32_t)WLED_LIMIT_TABLE_LEN - 1) {
        idx = (int32_t)WLED_LIMIT_TABLE_LEN - 1;
    }
    return s_limit_table[idx];
}

static uint8_t wled_cutoff_now(void)
{
    int16_t tntc;

    if (wled_sw_mirror_valid() == 0U) return 0U;

    tntc = SW6306_ReadTNTC();
    if (tntc >= WLED_NTC_OFF_C) {
        s_cut = 1U;
        return 1U;
    }

    if (s_cut != 0U) {
        if (tntc <= WLED_NTC_RECOVER_C) s_cut = 0U;
        return (s_cut != 0U) ? 1U : 0U;
    }
    return 0U;
}

static uint8_t wled_zero_capacity(void)
{
    if (SW6306_ReadVBAT() < 1000U) return 0U;
    return (SW6306_ReadCapacity() <= 0) ? 1U : 0U;
}

static void wled_set_pwm_now(uint16_t pwm)
{
    s_pwm = pwm;
    s_pwm_from = pwm;
    s_pwm_to = pwm;
    s_pwm_tick = WLED_RAMP_TICKS;
    s_pwm_dirty = 1U;
}

static void wled_protect_off(void)
{
    s_protected = 1U;
    s_sos_progress = 0U;
    s_sos_active = 0U;
    s_level = 0U;
    s_out = 0U;
    wled_set_pwm_now(0U);
}

static uint8_t wled_update_output(void)
{
    uint8_t out;

    if (wled_cutoff_now() != 0U) {
        if (s_protected == 0U || s_out != 0U) {
            wled_protect_off();
#if WLED_DEBUG_PRINT
            USART_Printf("[WLED] OFF: over temp, Tntc:%dC\r\n",
                         (int)SW6306_ReadTNTC());
#endif
            return 1U;
        }
        return 0U;
    }

    s_limit = wled_temp_limit();
    out = (s_level == 0U) ? 0U : ((s_level < s_limit) ? s_level : s_limit);
    if (out != s_out) {
        s_out = out;
        return 1U;
    }
    return 0U;
}

static void wled_set_brightness(uint16_t level)
{
    if (level > WLED_BRIGHTNESS_MAX) level = WLED_BRIGHTNESS_MAX;
    if (level != 0U && level < WLED_BRIGHTNESS_MIN) level = WLED_BRIGHTNESS_MIN;

    if (level == 0U) {
        s_level = 0U;
        s_out = 0U;
        s_protected = 0U;
        s_cut = 0U;
        wled_set_pwm_now(0U);
        return;
    }

    if (wled_cutoff_now() != 0U || wled_zero_capacity() != 0U) {
        wled_protect_off();
        return;
    }

    s_level = (uint8_t)level;
    s_protected = 0U;
    (void)wled_update_output();
}

/*********************** WLED 亮度映射与温控保护算法结束 ************************/

/*************************** WLED UI请求合并算法开始 ****************************/
/* UI线程只累计 Toggle / BrightnessStep RAM 请求；10ms算法节拍统一消费，
 * 避免界面直接改PWM、温控状态或SW6306端口。 */
static void wled_take_ui_requests(void)
{
    uint8_t toggle;
    int16_t step;
    int32_t level;
    uint8_t sos_req;

    taskENTER_CRITICAL();
    sos_req = s_sos_request;
    s_sos_request = 0U;
    toggle = s_toggle_request;
    s_toggle_request = 0U;
    step = s_step_request;
    s_step_request = 0;
    taskEXIT_CRITICAL();

    if (sos_req != 0U) {
        /* SOS shares WLED's fake-A2 state machine. WLED -> SOS makes an
         * OFF PWM edge, but returns s_level to ON in this same 10ms tick:
         * fake A2 stays owned with no remove/reinsert transient.
         * Use the normal brightness setter for SOS ON to retain its 0%-SOC
         * and NTC shutdown checks; it still feeds the same A1 meter policy.
         * SOS -> OFF leaves s_level=0, so the existing 200ms post-off
         * cleanup releases A1 once PWM reaches zero. */
        wled_set_brightness(0U);
        s_sos_active = (sos_req == 1U) ? 1U : 0U;
        s_sos_elapsed_ms = 0U;
        s_sos_progress = 0U;
        s_sos_off_tick = 1U;
        if (s_sos_active != 0U) wled_set_brightness(WLED_BRIGHTNESS_MAX);
        return;
    }
    if (s_sos_active != 0U) return;

    if (toggle != 0U) {
        if (s_level != 0U) {
            wled_set_brightness(0U);
        } else {
            wled_set_brightness(WLED_BRIGHTNESS_MAX / 2U);
        }
    }

    if (step != 0) {
        level = (int32_t)s_level + (int32_t)step;
        if (level > (int32_t)WLED_BRIGHTNESS_MAX) level = WLED_BRIGHTNESS_MAX;
        if (level < (int32_t)WLED_BRIGHTNESS_MIN) level = WLED_BRIGHTNESS_MIN;
        wled_set_brightness((uint16_t)level);
    }
}

/*************************** WLED UI请求合并算法结束 ****************************/

/************************** WLED 平滑亮度变化算法开始 ***************************/
/* 每次目标PWM变化时以“当前PWM”为新起点，在16个10ms tick内线性走到目标；
 * 渐变过程中再次调光也从当时PWM重新起算，因此连续无跳变。
 * 显式关灯与保护关断不渐变，直接归零。 */
static void wled_pwm_ramp(void)
{
    uint16_t want;

    if (s_pwm_tick >= WLED_RAMP_TICKS) return;

    s_pwm_tick++;
    if (s_pwm_tick >= WLED_RAMP_TICKS) {
        want = s_pwm_to;
    } else if (s_pwm_to >= s_pwm_from) {
        want = (uint16_t)((uint32_t)s_pwm_from +
               ((uint32_t)(s_pwm_to - s_pwm_from) * s_pwm_tick) / WLED_RAMP_TICKS);
    } else {
        want = (uint16_t)((uint32_t)s_pwm_from -
               ((uint32_t)(s_pwm_from - s_pwm_to) * s_pwm_tick) / WLED_RAMP_TICKS);
    }

    if (want != s_pwm) {
        s_pwm = want;
        s_pwm_dirty = 1U;
#if WLED_DEBUG_PRINT
        USART_Printf("[WLED] PWM:%u\r\n", (unsigned)s_pwm);
#endif
    }
}

/************************** WLED 平滑亮度变化算法结束 ***************************/

/*************************** WLED 独占A2计量状态机 ***************************/
/* A2只承担假插入；A1启用真实VBUS插入检测，不再与WLED共享状态。
 * 端口命令通过button_task投递SW6306_task，只有新鲜且成功的PortStatus数据能确认状态。 */
static void wled_request_port(wled_port_cmd_t cmd)
{
    if (s_port_cmd == WLED_PORT_CMD_NONE) s_port_cmd = cmd;
}

static void wled_meter_path_tick(void)
{
    uint32_t seq = SW6306_PortReadSequence();
    uint8_t fresh = (seq != 0U && seq != s_seen_ports_seq);
    uint8_t a2_on = SW6306_IsPortA2ON() != 0U;
    uint8_t real_path = (SW6306_IsPortC1ON() != 0U ||
                         SW6306_IsPortA1ON() != 0U ||
                         SW6306_IsCharging() != 0U);
    uint8_t want = (s_level != 0U || s_sos_active != 0U);

    if (SW6306_IsInitialized() == 0U) {
        s_ports_valid = s_a2_pending = s_fake_a2_owned = 0U;
        return;
    }
    if (fresh) {
        s_seen_ports_seq = seq;
        s_ports_valid = 1U;
        s_fake_a2_owned = a2_on; /* A2独占：无需区分手动/假插入所有权 */
        if ((s_a2_pending == 1U && a2_on) ||
            (s_a2_pending == 2U && !a2_on)) {
            s_a2_pending = 0U;
            s_port_wait_ticks = 0U;
        }
    }
    if (s_a2_pending != 0U &&
        ++s_port_wait_ticks >= WLED_FAKE_A2_RETRY_TICKS) {
        s_a2_pending = 0U;
        s_port_wait_ticks = 0U;
        s_ports_valid = 0U; /* 超时后等待新快照，避免无效命令高速循环 */
    }

    if (want) {
        s_post_off_ticks = 0U;
        if (real_path) {
            /* C1/A1实口已打开时立即释放假A2；不再等待A1所有权移交。 */
            if (s_ports_valid && a2_on && s_a2_pending == 0U) {
                wled_request_port(WLED_PORT_CMD_A2_REMOVE);
                s_a2_pending = 2U;
                s_port_wait_ticks = 0U;
            }
        } else if (s_ports_valid && !a2_on && s_a2_pending == 0U) {
            wled_request_port(WLED_PORT_CMD_A2_INSERT);
            s_a2_pending = 1U;
            s_port_wait_ticks = 0U;
        }
        return;
    }
    /* 关灯后200ms移除A2，不触碰真实A1。 */
    if (s_ports_valid && a2_on && s_a2_pending == 0U && s_pwm == 0U) {
        if (++s_post_off_ticks >= WLED_FAKE_A2_POST_OFF_TICKS) {
            wled_request_port(WLED_PORT_CMD_A2_REMOVE);
            s_a2_pending = 2U;
            s_port_wait_ticks = 0U;
            s_post_off_ticks = 0U;
        }
    } else {
        s_post_off_ticks = 0U;
    }
}
/************************* WLED 独占A2计量状态机结束 **************************/

/************************* WLED 算法调度与状态接口开始 **************************/
/* button_task以10ms推进快速算法、500ms推进低频兜底保护；
 * PWM由button_task执行，A2假插入由SW6306_task统一执行。 */
void WLED_AlgoInit(void)
{
    s_level = 0U;
    s_out = 0U;
    s_limit = WLED_BRIGHTNESS_MAX;
    s_protected = 0U;
    s_cut = 0U;

    s_pwm = 0U;
    s_pwm_from = 0U;
    s_pwm_to = 0U;
    s_pwm_tick = WLED_RAMP_TICKS;
    s_pwm_dirty = 1U;

    s_fake_a2_owned = 0U;
    s_a2_pending = 0U;
    s_ports_valid = 0U;
    s_seen_ports_seq = 0U;
    s_port_wait_ticks = 0U;
    s_post_off_ticks = 0U;
    s_port_cmd = WLED_PORT_CMD_NONE;

    s_toggle_request = 0U;
    s_step_request = 0;
    s_sos_request = 0U;
    s_sos_active = 0U;
    s_sos_off_tick = 0U;
    s_sos_progress = 0U;
    s_sos_elapsed_ms = 0U;
}

void WLED_AlgoRequestToggle(void)
{
    taskENTER_CRITICAL();
    s_toggle_request ^= 1U;
    taskEXIT_CRITICAL();
}

void WLED_AlgoRequestBrightnessStep(int8_t step)
{
    taskENTER_CRITICAL();
    s_step_request += step;
    taskEXIT_CRITICAL();
}

uint8_t WLED_AlgoSOSProgress(void)
{
    return s_sos_progress;
}

void WLED_AlgoRequestSOS(uint8_t enable)
{
    taskENTER_CRITICAL();
    s_sos_request = (enable != 0U) ? 1U : 2U;
    s_toggle_request = 0U;
    s_step_request = 0;
    taskEXIT_CRITICAL();
}

/* Morse on-pulses use hardware WLED_PWM_MAX=1023, not the normal
 * WLED_BRIGHTNESS_MAX^2=625. Enforce peak_PWM * total_on_ms /
 * period <= squared continuous thermal level, with >=5s per cycle.
 * This increases the OFF gap as the case becomes hot. Hard NTC 60C trip
 * and zero-capacity shutdown still operate independently. */
static uint16_t wled_sos_pwm(void)
{
    uint32_t period, allowed, unit;
    uint8_t i;

    if (s_sos_off_tick != 0U) {
        s_sos_off_tick = 0U;
        return 0U;
    }
    if (!wled_sw_mirror_valid() || s_limit == 0U) {
        s_sos_elapsed_ms = 0U;
        s_sos_progress = 0U;
        return 0U;
    }

    allowed = wled_level_to_pwm(s_limit);
    period = (1500UL * WLED_PWM_MAX + allowed - 1UL) / allowed;
    if (period < 5000UL) period = 5000UL;
    if (s_sos_elapsed_ms < SOS_TRANSMIT_MS)
        s_sos_progress = (uint8_t)(100U * s_sos_elapsed_ms / SOS_TRANSMIT_MS);
    else if (s_sos_elapsed_ms < period)
        s_sos_progress = (uint8_t)(100U * (s_sos_elapsed_ms - SOS_TRANSMIT_MS) /
                                   (period - SOS_TRANSMIT_MS));
    else
        s_sos_progress = 100U;
    unit = s_sos_elapsed_ms / 100U;

    for (i = 0U; i < sizeof(s_sos_pulse_start); i++) {
        uint8_t begin = s_sos_pulse_start[i];
        uint8_t len = (i >= 3U && i < 6U) ? 3U : 1U;
        if (unit >= begin && unit < (uint32_t)begin + len) break;
    }

    s_sos_elapsed_ms += WLED_ALGO_TICK_MS;
    if (s_sos_elapsed_ms >= period) s_sos_elapsed_ms = 0U;
    return (i < sizeof(s_sos_pulse_start)) ? WLED_PWM_MAX : 0U;
}

void WLED_AlgoTick10ms(void)
{
    uint8_t changed;
    uint16_t target;

    wled_take_ui_requests();
    wled_meter_path_tick();

    changed = wled_update_output();
#if WLED_DEBUG_PRINT
    if (changed != 0U) {
        USART_Printf("[WLED] limit L%u->L%u Tntc:%dC\r\n",
                     (unsigned)s_level, (unsigned)s_out,
                     (int)SW6306_ReadTNTC());
    }
#else
    (void)changed;
#endif

    if (s_sos_active != 0U) {
        target = wled_sos_pwm();
        if (target != s_pwm) wled_set_pwm_now(target); /* exact Morse edges, no ramp */
        return;
    }

    target = wled_level_to_pwm(s_out);
    if (target != s_pwm_to) {
        s_pwm_from = s_pwm;
        s_pwm_to = target;
        s_pwm_tick = 0U;
    }

    /* A2 计量通路在后台切换，照明继续按目标亮度渐变。 */
    wled_pwm_ramp();
}

void WLED_AlgoUpdate500ms(void)
{
    if (s_level != 0U && wled_zero_capacity() != 0U) {
        wled_protect_off();
#if WLED_DEBUG_PRINT
        USART_Printf("[WLED] OFF: zero capacity\r\n");
#endif
    }
}

uint8_t WLED_AlgoTakePwm(uint16_t *pwm)
{
    if (s_pwm_dirty == 0U || pwm == 0) return 0U;
    *pwm = s_pwm;
    s_pwm_dirty = 0U;
    return 1U;
}

wled_port_cmd_t WLED_AlgoTakePortCommand(void)
{
    wled_port_cmd_t cmd = s_port_cmd;
    s_port_cmd = WLED_PORT_CMD_NONE;
    return cmd;
}

uint16_t WLED_AlgoGetBrightness(void)
{
    return s_level;
}

uint16_t WLED_AlgoGetOutputLevel(void)
{
    return s_out;
}

uint16_t WLED_AlgoGetPwm(void)
{
    return s_pwm;
}

uint8_t WLED_AlgoIsOn(void)
{
    return (s_level != 0U) ? 1U : 0U;
}

uint8_t WLED_AlgoIsProtectedOff(void)
{
    return s_protected;
}

uint8_t WLED_AlgoOwnsFakeA2(void)
{
    return s_fake_a2_owned;
}

/* Read-only interlock for SW6306 idle-port cleanup (called in another task).
 * Includes pending A2 confirmations and delayed release after PWM turns off. */
uint8_t WLED_AlgoMeterBusy(void)
{
    return (s_level != 0U || s_sos_active != 0U ||
            s_pwm != 0U || s_fake_a2_owned != 0U ||
            s_a2_pending != 0U || s_port_cmd != WLED_PORT_CMD_NONE ||
            s_sos_request == 1U || s_toggle_request != 0U) ? 1U : 0U;
}
/************************* WLED 算法调度与状态接口结束 **************************/
