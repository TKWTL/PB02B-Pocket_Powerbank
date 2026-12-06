/*
 * sw6306_algo.c - SW6306 business logic
 *
 * Application policy is divided into independent algorithm sections below.
 * SW6306_task remains the single hardware executor.
 */
#include "sw6306_algo.h"
#include "sw6306.h"
#include "wled_algo.h"
#include "framework/nvm_store.h"
#include "framework/pm_api.h"
#include "FreeRTOS.h"
#include "task.h"

#define SW6306_ALGO_START_CONFIRM_SAMPLES   2U
#define SW6306_ALGO_STOP_CONFIRM_SAMPLES    4U
#define SW6306_ALGO_MIN_FULL_ENERGY_MWH   500.0f
#define SW6306_ALGO_MAX_SESSION_RATIO       1.25f

#define SW6306_CMD_PROTOCOL       (1U << 0)
#define SW6306_CMD_PPS_BROADCAST  (1U << 1)
#define SW6306_CMD_UFCS_BROADCAST (1U << 2)
#define SW6306_CMD_POWER          (1U << 3)
#define SW6306_CMD_LEARN_ENABLE   (1U << 4)
#define SW6306_CMD_RECORD_FACTORY (1U << 5)
#define SW6306_CMD_REINIT         (1U << 6)
#define SW6306_CMD_LEARN_REARM    (1U << 7)
#define SW6306_CMD_LOW_CURRENT    (1U << 8)
#define SW6306_CMD_UNUSED_REMOVE  (1U << 9)
#define SW6306_CMD_C1_INSERT      (1U << 10)
#define SW6306_CMD_FORCE_OFF      (1U << 11)
#define SW6306_CMD_C1_REMOVE      (1U << 12)
#define SW6306_CMD_TRANSPORT      (1U << 13)
#define SW6306_CMD_PORT_QC        (1U << 14)
#define SW6306_CMD_C1_ROLE        (1U << 15)

sw6306_algo_config_t SW6306_AlgoConfig = {
    1U, 1U,             /* PD out/in */
    1U, 1U, 1U,         /* PD to SCP/VOOC/UFCS：默认响应 */
    1U, 1U,             /* PPS1/PPS3 */
    1U, 1U,             /* QC/FCP */
    1U, 1U,             /* AFC out/in */
    1U, 1U, 1U,         /* HVSCP out/LVSCP out/SCP in */
    1U, 1U,             /* PE/SFCP */
    1U, 1U,             /* VOOC out/in */
    1U,                 /* SVOOC */
    1U, 1U,             /* UFCS out/in */
    55, 30              /* output/input W */
};

/***************************** 通用命令请求机制开始 *****************************/
/* UI/算法只置 RAM bit；真正的 SW6306 寄存器写由 SW6306_task 调用
 * SW6306_AlgoProcessCommands() 串行执行，避免 UI 线程直接发 I2C。 */
/* PORTQC仅禁止该口快充能力，不会物理关断5V/CC。默认全开。 */
uint8_t SW6306_PortC1InFast = 1U;
uint8_t SW6306_PortC1OutFast = 1U;
uint8_t SW6306_PortA1OutFast = 1U;
uint8_t SW6306_C1InputEnable = 1U;
uint8_t SW6306_C1OutputEnable = 1U;
static volatile uint16_t s_commands;
static volatile uint8_t s_transport_denied;
static void sw6306_fault_offer_notice(uint8_t code, uint8_t severity);
static volatile uint8_t s_special_toggle_req;
static volatile sw6306_special_mode_t s_special_mode;
static volatile uint8_t s_a1_port_request; /* 真实A1人工插入/拔出 */
static volatile uint8_t s_a2_port_request; /* WLED独占A2假插入/拔出 */
static uint8_t s_a1_auto_off = 0xFFU; /* 0/1为已应用值，0xFF强制重配置 */
static uint32_t s_last_high_load_tick;
static uint8_t s_slow_stop_count;
static uint8_t s_lc_verify_pending, s_lc_retry_count;

/* RAM-only parameters; not written to NVM. */
uint16_t SW6306_LowCurrentThreshold_mA = 80U;
/* 5s,10s,30s,1min(default),5min,15min,30min,Disabled. */
int32_t SW6306_AutoOffTimeIndex = 7; /* 硬件A1空载关断为主；软件全关仅手动启用 */
int32_t SW6306_AutoOffThreshold_mA = 12;
static const uint16_t s_auto_off_seconds[7] = {5U,10U,30U,60U,300U,900U,1800U};
static uint32_t s_auto_off_start;
static uint8_t s_auto_off_running, s_auto_off_fired;

void SW6306_AlgoResetAutoOffTimer(void)
{
    s_auto_off_running = 0U;
    s_auto_off_fired = 0U;
}


/* 小电流模式的空闲超时：超过这么久没有高负载，就自动退出该模式。
 * 用宏（编译期常量）而不是 RAM 变量——退出判据（本文件的 100ms 服务）
 * 和剩余时间显示（SW6306_AlgoGetLowCurrentRemainingMs）必须永远一致，
 * 宏从根上排除"两个 RAM 值不同步"的可能。
 * 量产值：60 分钟（1 小时）；实验时可临时改为 1。 */
#define SW6306_LOW_CURRENT_TIMEOUT_MIN   60UL
#define SW6306_LOW_CURRENT_TIMEOUT_MS    (SW6306_LOW_CURRENT_TIMEOUT_MIN * 60000UL)

static void sw6306_algo_set_command(uint16_t mask)
{
    taskENTER_CRITICAL();
    s_commands |= mask;
    taskEXIT_CRITICAL();
}

static uint16_t sw6306_algo_take_commands(void)
{
    uint16_t cmd;
    taskENTER_CRITICAL();
    cmd = s_commands;
    s_commands = 0U;
    taskEXIT_CRITICAL();
    return cmd;
}

static void sw6306_algo_restore_commands(uint16_t mask)
{
    if (mask == 0U) return;
    taskENTER_CRITICAL();
    s_commands |= mask;
    taskEXIT_CRITICAL();
}
/***************************** 通用命令请求机制结束 *****************************/

/******************************* 容量学习算法开始 *******************************/
/* 容量学习固定常开，不再提供 UI enable。
 * “确保 LEARNEN=1”和“清 LEARN_END 重新武装”必须分离：
 *   1. 上电/驱动重初始化只设置 LEARNEN，不清完成标志；
 *   2. CapacityLoad 读到 DONE 后，说明本次完整 UVLO->再充电学习已经完成，
 *      SW6306 的 maxcap 已成为新的学习容量；算法只在首次观察到 DONE 时请求 re-arm；
 *   3. re-arm 仅清 LEARN_END 并保持 LEARNEN=1，等待下一次真正的完整学习条件。
 * SOH = 当前学习得到的 max energy / 手动 Record SOH 保存的 factory energy。
 * EFC session 与容量学习彼此独立：前者统计使用量，后者更新 SW6306 的满容量估计。 */
static sw6306_learn_state_t s_learn_state = SW6306_LEARN_ST_UNKNOWN;

static void sw6306_algo_update_capacity_learning(void)
{
    sw6306_learn_state_t now = SW6306_ReadLearnState();

    if (now == SW6306_LEARN_ST_DONE && s_learn_state != SW6306_LEARN_ST_DONE) {
        /* 以0xA2 LEARN_END状态转移确认真正的学习完成。
         * 0x15[5]是事件提示，不能单独作为完成判据；保留原re-arm逻辑。 */
        sw6306_fault_offer_notice(100U, 1U);
        sw6306_algo_set_command(SW6306_CMD_LEARN_REARM);
    }
    s_learn_state = now;
}
/******************************* 容量学习算法结束 *******************************/

/************************ SW6306 故障及轻量通知开始 ************************/
/* REG0x15 = W1C事件，0x18[7:6] = 仍在进行的保护关断，
 * REG0x2A/2B/2C = 历史原因；不得把历史位误认作持续故障。
 * StatusLoad的完整成功序号是唯一新鲜数据依据；这里不增加周期I2C读取。
 * RAM只保存最近一次故障及累计次数，暂不提供浏览/RTC/NVM。 */
static sw6306_fault_view_t s_fault;
static sw6306_notice_t s_notice;
static uint8_t s_notice_pending;
static uint32_t s_fault_seen_seq;
static uint8_t s_fault_prev_events, s_fault_prev_active, s_fault_prev_full;
static uint8_t s_full_stop_latched, s_uvlo_stop_latched; /* 普通充满/UVLO的连续关断状态不重复报E13 */
static uint32_t s_fault_prev_details;

const char *SW6306_AlgoNoticeText(uint8_t code)
{
    switch (code) {
    case 1: return "BAT UVLO";
    case 2: return "BAT OVERVOLT";
    case 3: return "CHIP OVERHEAT";
    case 4: return "NTC OVERHEAT";
    case 5: return "VBUS SHORT";
    case 6: return "VBUS OVERLOAD";
    case 7: return "VBUS OVERVOLT";
    case 8: return "CHARGE TIMEOUT";
    case 9: return "BAT TOO LOW";
    case 10: return "DPDM OVERVOLT";
    case 11: return "CC OVERVOLT";
    case 12: return "TEMP LIMIT";
    case 13: return "POWER PROTECT";
    case 100: return "CAP LEARN DONE";
    case 101: return "LOW CURRENT ERROR";
    case 102: return "CHARGE COMPLETE";
    case 103: return "DISCHARGE UVLO";
    default: return "NO FAULT";
    }
}

static uint8_t sw6306_fault_decode(const sw6306_fault_snapshot_t *s)
{
    if (s->event0 & SW6306_FAULT0_UVLO) return 1U;
    if ((s->discharge & SW6306_FAULT1_OV_BAT) || (s->charge & SW6306_FAULT2_OV_BAT)) return 2U;
    if ((s->discharge & SW6306_FAULT1_OT_CHIP) || (s->charge & SW6306_FAULT2_OT_CHIP)) return 3U;
    if ((s->discharge & SW6306_FAULT1_OT_NTC) || (s->charge & SW6306_FAULT2_OT_NTC)) return 4U;
    if (s->discharge & SW6306_FAULT1_SHT_BUS) return 5U;
    if (s->discharge & SW6306_FAULT1_OL_BUS) return 6U;
    if ((s->discharge & (SW6306_FAULT1_SOV_BUS | SW6306_FAULT1_FOV_BUS)) ||
        (s->charge & (SW6306_FAULT2_SOV_BUS | SW6306_FAULT2_FOV_BUS))) return 7U;
    if (s->charge & SW6306_FAULT2_OT) return 8U;
    if (s->charge & SW6306_FAULT2_BATLOW) return 9U;
    if (s->extra & SW6306_FAULT3_OV_DPDM) return 10U;
    if (s->extra & SW6306_FAULT3_OV_CC) return 11U;
    if (s->extra & (SW6306_FAULT3_DCHG_62368UT |
                    SW6306_FAULT3_CHG_62368UT |
                    SW6306_FAULT3_CHG_62368OT)) return 12U;
    if ((s->event0 & (SW6306_FAULT0_CHGERR | SW6306_FAULT0_DISCHGERR)) ||
        (s->system & (SW6306_SYS_STAT_CHGERR | SW6306_SYS_STAT_DISCHGERR))) return 13U;
    return 0U;
}

static void sw6306_fault_offer_notice(uint8_t code, uint8_t severity)
{
    /* 重大告警优先；旧Toast若尚未被UI消费，低优先级不能覆盖。 */
    taskENTER_CRITICAL();
    if (!s_notice_pending || severity >= s_notice.severity) {
        s_notice.code = code;
        s_notice.severity = severity;
        s_notice_pending = 1U;
    }
    taskEXIT_CRITICAL();
}

void SW6306_AlgoGetFaultView(sw6306_fault_view_t *out)
{
    if (!out) return;
    taskENTER_CRITICAL();
    *out = s_fault;
    taskEXIT_CRITICAL();
}

uint8_t SW6306_AlgoTakeNotice(sw6306_notice_t *out)
{
    uint8_t has;
    if (!out) return 0U;
    taskENTER_CRITICAL();
    has = s_notice_pending;
    if (has) {
        *out = s_notice;
        s_notice_pending = 0U;
    }
    taskEXIT_CRITICAL();
    return has;
}

static void sw6306_fault_poll(void)
{
    sw6306_fault_snapshot_t snap;
    uint32_t seq = SW6306_StatusReadSequence();
    uint32_t details;
    uint8_t event_err, live, code, new_fault;
    uint8_t fresh_events, full_event, uvlo_event, normal_uvlo;
    uint8_t charge_new_reason, discharge_new_reason;
    sw6306_fault_snapshot_t filtered;

    if (seq == 0U || seq == s_fault_seen_seq) return;
    s_fault_seen_seq = seq;
    SW6306_GetFaultSnapshot(&snap);

    /* CHGD与充电异常共用0x15[3]，需结合0x2B[5]与新增原因判断。
     * 与PB10A一致，充满不视作E13；UVLO为正常放电终止，不纳入故障历史。
     * 真实并发保护原因仍走故障解码，信息事件只使用Nxx通知。 */
    fresh_events = snap.event0 & (uint8_t)~s_fault_prev_events;
    full_event = ((snap.charge & SW6306_FAULT2_FULL) != 0U &&
                  (snap.charge & (uint8_t)~SW6306_FAULT2_FULL) == 0U &&
                  (snap.event0 & SW6306_FAULT0_CHGERR) != 0U &&
                  ((snap.charge & SW6306_FAULT2_FULL & (uint8_t)~s_fault_prev_full) != 0U ||
                   ((fresh_events & SW6306_FAULT0_CHGERR) != 0U &&
                    (snap.system & SW6306_SYS_STAT_CHGERR) == 0U))) ? 1U : 0U;
    uvlo_event = (fresh_events & SW6306_FAULT0_UVLO) != 0U;
    /* 0x2A/0x2C为历史原因；不能因为过去的历史位还在，就把本次正常UVLO
     * 归咎于旧故障。只有新出现的放电保护原因才与UVLO分别上报。 */
    charge_new_reason = ((snap.charge & (uint8_t)~SW6306_FAULT2_FULL) &
                          (uint8_t)~(s_fault_prev_details >> 8)) != 0U;
    discharge_new_reason = ((snap.discharge & (uint8_t)~s_fault_prev_details) != 0U ||
                             ((snap.extra & (SW6306_FAULT3_DCHG_62368UT |
                                             SW6306_FAULT3_OV_DPDM | SW6306_FAULT3_OV_CC)) &
                              (uint8_t)~(s_fault_prev_details >> 16)) != 0U);
    if (snap.system & SW6306_SYS_STAT_CHGING) s_full_stop_latched = 0U;
    if (full_event) s_full_stop_latched = 1U;
    if (charge_new_reason) s_full_stop_latched = 0U;
    if ((snap.system & SW6306_SYS_STAT_DISCHGERR) == 0U &&
        (snap.event0 & SW6306_FAULT0_UVLO) == 0U) s_uvlo_stop_latched = 0U;
    if (uvlo_event && !discharge_new_reason) s_uvlo_stop_latched = 1U;
    if (discharge_new_reason) s_uvlo_stop_latched = 0U;
    normal_uvlo = s_uvlo_stop_latched;

    filtered = snap;
    filtered.event0 &= (uint8_t)~SW6306_FAULT0_UVLO;
    if (s_full_stop_latched) {
        filtered.event0 &= (uint8_t)~SW6306_FAULT0_CHGERR;
        filtered.system &= (uint8_t)~SW6306_SYS_STAT_CHGERR;
    }
    if (normal_uvlo) {
        filtered.event0 &= (uint8_t)~SW6306_FAULT0_DISCHGERR;
        filtered.system &= (uint8_t)~SW6306_SYS_STAT_DISCHGERR;
    }

    /* FULL不是故障；REG0x2C[7:6]是芯片按键编码，不参与故障签名。 */
    details = (uint32_t)snap.discharge |
              ((uint32_t)(snap.charge & (uint8_t)~SW6306_FAULT2_FULL) << 8) |
              ((uint32_t)(snap.extra & 0x1FU) << 16);
    event_err = filtered.event0 & (SW6306_FAULT0_CHGERR | SW6306_FAULT0_DISCHGERR);
    live = filtered.system & (SW6306_SYS_STAT_CHGERR | SW6306_SYS_STAT_DISCHGERR);
    new_fault = ((event_err && ((event_err & (uint8_t)~s_fault_prev_events) != 0U ||
                                 details != s_fault_prev_details)) ||
                 (!s_fault_prev_active && live) ||
                 (details && !s_fault_prev_details)) ? 1U : 0U;
    code = sw6306_fault_decode(&filtered);
    taskENTER_CRITICAL();
    if (new_fault && code != 0U) {
        s_fault.code = code;
        s_fault.severity = (code == 12U || code == 6U || code == 8U) ? 2U : 3U;
        if (s_fault.count != 0xFFFFU) ++s_fault.count;
        s_fault.event0 = snap.event0;
        s_fault.discharge = snap.discharge;
        s_fault.charge = snap.charge;
        s_fault.extra = snap.extra;
    }
    s_fault.system = snap.system;
    s_fault.active = (live != 0U) ? 1U : 0U;
    taskEXIT_CRITICAL();

    /* 真实故障优先于普通通知；同一快照内的充满/UVLO不覆盖故障。 */
    if (uvlo_event) sw6306_fault_offer_notice(103U, 1U);
    if (full_event) sw6306_fault_offer_notice(102U, 1U);
    if (new_fault && code != 0U) sw6306_fault_offer_notice(code, s_fault.severity);

    s_fault_prev_events = snap.event0;
    s_fault_prev_full = snap.charge & SW6306_FAULT2_FULL;
    s_fault_prev_active = live;
    s_fault_prev_details = details;
    /* 快照及通知入RAM后才清事件。0x2A～0x2C不可写1清零。 */
    if (snap.event0 != 0U) SW6306_ClearEvents(snap.event0);
}
/************************ SW6306 故障及轻量通知结束 **************************/

/************************ SW6306 分层寄存器Load算法开始 ************************/
/* 保留原SW6306_task的100ms错相访问，避免把多组I2C读集中到同一时刻：
 *   phase0: ADC
 *   phase1: Status + NTC换算
 *   phase2: Port status
 *   phase3: 留空（保持原Port→Power约200ms间隔）
 *   phase4: Power
 * 上述完整周期约500ms。Capacity/能量计只在每两个完整周期读取一次，即约1s；
 * EFC/容量学习只在fresh Capacity镜像到达后推进。 */
static uint8_t s_load_phase;
static uint8_t s_capacity_cycle;

void SW6306_AlgoLoadStep(void)
{
    if (!SW6306_IsInitialized()) return;

    switch (s_load_phase) {
    case 0U:
        SW6306_ADCLoad();
        break;
    case 1U: {
        uint32_t before = SW6306_StatusReadSequence();
        uint8_t expected;
        SW6306_StatusLoad();
        expected = (s_special_mode == SW6306_SPECIAL_LOW_CURRENT) ? 1U : 0U;
        if (s_lc_verify_pending != 0U && SW6306_StatusReadSequence() != before) {
            if ((SW6306_IsLowCurrentMode() != 0U) == (expected != 0U)) {
                s_lc_verify_pending = 0U;
                s_lc_retry_count = 0U;
            } else if (s_lc_retry_count < 2U) {
                ++s_lc_retry_count;
                sw6306_algo_set_command(SW6306_CMD_LOW_CURRENT);
            } else {
                s_lc_verify_pending = 0U;
                sw6306_fault_offer_notice(101U, 2U);
                if (expected != 0U) {
                    s_special_mode = SW6306_SPECIAL_NONE;
                    sw6306_algo_set_command(SW6306_CMD_LOW_CURRENT | SW6306_CMD_POWER);
                }
            }
        }
        SW6306_NTCTempLoad();
        break;
    }
    case 2U:
        SW6306_PortStatusLoad();
        break;
    case 3U:
        break;
    default:
        SW6306_PowerLoad();
        /* IsInitialized()现在是纯RAM查询；芯片独立复位/配置丢失只允许在
         * fresh PowerLoad之后由ValidateInitialized()判定。 */
        if (SW6306_ValidateInitialized() != 0U) {
            if (++s_capacity_cycle >= 2U) {
                s_capacity_cycle = 0U;
                SW6306_CapacityLoad();
                /* 失败时镜像仍是旧数据，不允许用 stale capacity 推进学习/EFC。 */
                if (SW6306_CapacityLoadOK() != 0U) {
                    SW6306_AlgoUpdate();
                }
            }
        }
        break;
    }

    s_load_phase++;
    if (s_load_phase >= 5U) s_load_phase = 0U;
}

void SW6306_AlgoLoadAll(void)
{
    if (!SW6306_IsInitialized()) return;

    /* 唤醒预取可由load_task调用，因此这里只刷新driver镜像，不推进由
     * SW6306_task独占的Load相位/EFC状态。 */
    SW6306_ADCLoad();
    SW6306_StatusLoad();
    SW6306_NTCTempLoad();
    SW6306_PortStatusLoad();
    SW6306_PowerLoad();
    if (SW6306_ValidateInitialized() != 0U) {
        /* 唤醒预取只刷新镜像；成功/失败都不推进学习或EFC状态机。 */
        SW6306_CapacityLoad();
    }
}
/************************ SW6306 分层寄存器Load算法结束 ************************/

/***************************** EFC 容量统计算法开始 *****************************/
/* SW6306 内部能量计负责积分，MCU 不做 V*I*time。
 * 每个连续放电 session 开始时锁存 E_start 与当时的 E_full；
 * 结束时使用最后一个明确处于放电态的 E_end：
 *   ΔEFC = (E_start - E_end) / E_full_start
 * 这样循环数始终按当次电池实际可用容量归一化，SOH 下降后不会继续按出厂 Wh 计算。
 * 开始/停止分别用连续样本确认；重初始化、能量倒增或异常超额 session 直接丢弃。 */
typedef struct {
    uint8_t active;
    uint8_t start_count;
    uint8_t stop_count;
    float candidate_start_mwh;
    float candidate_full_mwh;
    float candidate_end_mwh;
    float last_discharge_mwh;
    float start_mwh;
    float full_mwh;
} sw6306_discharge_session_t;

static sw6306_discharge_session_t s_session;


static void sw6306_algo_finalize_session(float end_mwh)
{
    float delta_mwh;
    float delta_cycles;

    if (!s_session.active) return;

    if (s_session.full_mwh < SW6306_ALGO_MIN_FULL_ENERGY_MWH ||
        end_mwh >= s_session.start_mwh) {
        SW6306_AlgoInvalidateDischargeSession();
        return;
    }

    delta_mwh = s_session.start_mwh - end_mwh;
    if (delta_mwh > s_session.full_mwh * SW6306_ALGO_MAX_SESSION_RATIO) {
        SW6306_AlgoInvalidateDischargeSession();
        return;
    }

    delta_cycles = delta_mwh / s_session.full_mwh;
    if (delta_cycles > 0.0f) {
        nvm_add_equivalent_cycles(delta_cycles);
    }

    SW6306_AlgoInvalidateDischargeSession();
}

void SW6306_AlgoInit(void)
{
    SW6306_AlgoInvalidateDischargeSession();
    s_learn_state = SW6306_LEARN_ST_UNKNOWN;
    s_load_phase = 0U;
    s_capacity_cycle = 1U;
    s_special_mode = SW6306_SPECIAL_NONE;
    s_fault_seen_seq = 0U;
    s_fault_prev_events = s_fault_prev_active = s_fault_prev_full = 0U;
    s_full_stop_latched = s_uvlo_stop_latched = 0U;
    s_fault_prev_details = 0U;
    s_notice_pending = 0U;
    s_fault = (sw6306_fault_view_t){0};
    s_transport_denied = 0U;
    s_a1_port_request = s_a2_port_request = 0U;
    s_a1_auto_off = 0xFFU;
    s_special_toggle_req = 0U;
    s_slow_stop_count = 0U;
    s_lc_verify_pending = s_lc_retry_count = 0U;
    SW6306_AlgoResetAutoOffTimer();
    s_last_high_load_tick = xTaskGetTickCount();

    /* 算法层配置是唯一真实配置源；容量学习固定常开。
     * 注意这里只“确保使能”，不清 LEARN_END。 */
    taskENTER_CRITICAL();
    s_commands = SW6306_CMD_PROTOCOL |
                 SW6306_CMD_POWER |
                 SW6306_CMD_LEARN_ENABLE |
                 SW6306_CMD_PORT_QC |
                 SW6306_CMD_C1_ROLE |
                 SW6306_CMD_UNUSED_REMOVE;
    taskEXIT_CRITICAL();
}

void SW6306_AlgoInvalidateDischargeSession(void)
{
    s_session.active = 0U;
    s_session.start_count = 0U;
    s_session.stop_count = 0U;
    s_session.candidate_start_mwh = 0.0f;
    s_session.candidate_full_mwh = 0.0f;
    s_session.candidate_end_mwh = 0.0f;
    s_session.last_discharge_mwh = 0.0f;
    s_session.start_mwh = 0.0f;
    s_session.full_mwh = 0.0f;
}

void SW6306_AlgoUpdate(void)
{
    uint8_t discharging;
    float remain_mwh;
    float full_mwh;

    if (!SW6306_IsInitialized()) {
        s_learn_state = SW6306_LEARN_ST_UNKNOWN;
        SW6306_AlgoInvalidateDischargeSession();
        return;
    }

    sw6306_algo_update_capacity_learning();

    discharging = SW6306_IsDischarging() ? 1U : 0U;
    remain_mwh = SW6306_ReadRemainEnergy_mWh();
    full_mwh = SW6306_ReadMaxEnergy_mWh();

    if (!s_session.active) {
        if (discharging) {
            if (s_session.start_count == 0U) {
                /* Keep the first sample, not the confirmation sample, so startup energy
                 * loss during debounce is still included in the session delta. */
                s_session.candidate_start_mwh = remain_mwh;
                s_session.candidate_full_mwh = full_mwh;
            }
            if (s_session.start_count < SW6306_ALGO_START_CONFIRM_SAMPLES) {
                s_session.start_count++;
            }
            if (s_session.start_count >= SW6306_ALGO_START_CONFIRM_SAMPLES) {
                if (s_session.candidate_full_mwh >= SW6306_ALGO_MIN_FULL_ENERGY_MWH &&
                    s_session.candidate_start_mwh > 0.0f) {
                    s_session.start_mwh = s_session.candidate_start_mwh;
                    s_session.full_mwh = s_session.candidate_full_mwh;
                    s_session.last_discharge_mwh = remain_mwh;
                    s_session.active = 1U;
                    s_session.stop_count = 0U;
                } else {
                    s_session.start_count = 0U;
                }
            }
        } else {
            s_session.start_count = 0U;
        }
        return;
    }

    if (discharging) {
        /* Keep the most recent sample that is still unquestionably inside discharge.
         * If the next state is charging, using the first non-discharge sample would
         * subtract some newly charged energy and under-count the session. */
        s_session.last_discharge_mwh = remain_mwh;
        s_session.stop_count = 0U;
        return;
    }

    if (s_session.stop_count == 0U) {
        s_session.candidate_end_mwh = s_session.last_discharge_mwh;
    }
    if (s_session.stop_count < SW6306_ALGO_STOP_CONFIRM_SAMPLES) {
        s_session.stop_count++;
    }
    if (s_session.stop_count >= SW6306_ALGO_STOP_CONFIRM_SAMPLES) {
        sw6306_algo_finalize_session(s_session.candidate_end_mwh);
    }
}
/***************************** EFC 容量统计算法结束 *****************************/



/*************************** 小电流与慢充策略开始 *******************************/
/* UI requests stay in RAM; this runs in SW6306_task. Low current ends after
 * 1h without IBUS>80mA. Slow charge halves current configured input power. */
/* Only the SW6306 task invokes this service; elapsed time uses FreeRTOS ticks.
 * 小电流模式、充电和独立的WLED假A2计量需求均不触发软件自动全关。 */
static void sw6306_auto_off_tick(uint32_t now)
{
    int32_t idx = SW6306_AutoOffTimeIndex;
    if (idx < 0 || idx >= 7 ||
        s_special_mode == SW6306_SPECIAL_LOW_CURRENT ||
        SW6306_IsCharging() || WLED_AlgoIsOn() || WLED_AlgoOwnsFakeA2() ||
        (!SW6306_IsPortA1ON() && !SW6306_IsPortC1ON()) ||
        SW6306_ReadIBUS() > (uint16_t)SW6306_AutoOffThreshold_mA) {
        SW6306_AlgoResetAutoOffTimer();
        return;
    }
    if (s_auto_off_fired) return;  /* Avoid repeated ForceOff while port mirror is stale. */
    if (!s_auto_off_running) {
        s_auto_off_start = now;
        s_auto_off_running = 1U;
    } else if ((uint32_t)(now - s_auto_off_start) >=
               pdMS_TO_TICKS((uint32_t)s_auto_off_seconds[idx] * 1000U)) {
        s_auto_off_fired = 1U;
        s_auto_off_running = 0U;
        sw6306_algo_set_command(SW6306_CMD_FORCE_OFF);
    }
}

void SW6306_AlgoService100ms(void)
{
    uint8_t toggle;
    sw6306_special_mode_t next;
    uint32_t now = xTaskGetTickCount();

    if (!SW6306_IsInitialized()) return;

    sw6306_fault_poll();

    taskENTER_CRITICAL();
    toggle = s_special_toggle_req;
    s_special_toggle_req = 0U;
    taskEXIT_CRITICAL();

    next = s_special_mode;
    if (toggle != 0U) {
        next = (next != SW6306_SPECIAL_NONE) ? SW6306_SPECIAL_NONE :
               (SW6306_IsCharging() ? SW6306_SPECIAL_SLOW_CHARGE : SW6306_SPECIAL_LOW_CURRENT);
    } else if (next == SW6306_SPECIAL_SLOW_CHARGE) {
        if (SW6306_IsCharging()) s_slow_stop_count = 0U;
        else if (++s_slow_stop_count >= 20U) next = SW6306_SPECIAL_NONE; /* 2s debounce */
    } else if (next == SW6306_SPECIAL_LOW_CURRENT) {
        if (SW6306_IsCharging()) {
            next = SW6306_SPECIAL_NONE;
        } else {
            if (SW6306_ReadIBUS() > SW6306_LowCurrentThreshold_mA) s_last_high_load_tick = now;
            if ((uint32_t)(now - s_last_high_load_tick) >=
                pdMS_TO_TICKS(SW6306_LOW_CURRENT_TIMEOUT_MS)) next = SW6306_SPECIAL_NONE;
        }
    }

    if (next != s_special_mode) {
        s_special_mode = next;
        s_lc_verify_pending = s_lc_retry_count = 0U;
        s_slow_stop_count = 0U;
        s_last_high_load_tick = now;
        sw6306_algo_set_command(SW6306_CMD_POWER | SW6306_CMD_LOW_CURRENT);
    }
    sw6306_auto_off_tick(now);
}

sw6306_special_mode_t SW6306_AlgoGetSpecialMode(void)
{
    return s_special_mode;
}

/* 小电流模式剩余时间（ms）。判据与 SW6306_AlgoService100ms() 里
 * "因空闲退出小电流"的那段完全一致，避免两处逻辑漂移：
 *   - 不在小电流模式 → 0
 *   - 正在充电（服务函数会立刻退出该模式）→ 0
 *   - 已超时（下一轮 100ms 服务就会退出）→ 0
 * 否则返回 timeout - elapsed。
 * s_last_high_load_tick 会被 100ms 服务更新，这里与它做无符号相减，
 * 天然兼容 tick 回绕。
 * 注意 tick→ms 用 portTICK_PERIOD_MS（与本工程其他处一致，如
 * pm_sleep_timer.c）——pdTICKS_TO_MS 在本 SDK 的 FreeRTOS 版本里不存在。 */
uint32_t SW6306_AlgoGetLowCurrentRemainingMs(void)
{
    uint32_t now, elapsed, timeout_ticks;

    if (s_special_mode != SW6306_SPECIAL_LOW_CURRENT) return 0U;
    if (SW6306_IsCharging()) return 0U;

    now = xTaskGetTickCount();
    timeout_ticks = pdMS_TO_TICKS(SW6306_LOW_CURRENT_TIMEOUT_MS);
    elapsed = (uint32_t)(now - s_last_high_load_tick);

    if (elapsed >= timeout_ticks) return 0U;
    return (uint32_t)((timeout_ticks - elapsed) * portTICK_PERIOD_MS);
}
/*************************** 小电流与慢充策略结束 *******************************/

/*************************** SW6306 配置应用算法开始 ****************************/
/* 协议、功率、容量学习常开、SOH基准记录和手动重初始化都由命令位合并，
 * 只在 SW6306_task 中执行实际寄存器操作。 */
void SW6306_AlgoProcessCommands(void)
{
    uint16_t cmd = sw6306_algo_take_commands();
    uint16_t retry = 0U; /* 包含bit14/15的延期命令，不能截断成uint8_t */
    uint8_t a1_event, a2_event;

    /* A1真实端口空载关断与WLED-A2不再关联。 */
    if (cmd & SW6306_CMD_REINIT) {
        SW6306_AlgoInvalidateDischargeSession();
        SW6306_MarkUninitialized();
        cmd &= (uint16_t)~SW6306_CMD_REINIT;
    }

    if (!SW6306_IsInitialized()) {
        /* Configuration commands survive until the task has reinitialized the device. */
        sw6306_algo_restore_commands(cmd);
        return;
    }

    /* WLED仅使用A2，A1只在低电流模式期间关闭硬件空载判定。 */
    {
        uint8_t enable = (s_special_mode != SW6306_SPECIAL_LOW_CURRENT) ? 1U : 0U;
        if (enable != s_a1_auto_off) {
            SW6306_A1AutoOffSet(enable);
            s_a1_auto_off = enable;
        }
    }

    /* 厂商不允许在快充会话中直接关闭协议/端口快充。将变更保留至端口真正空闲。
     * 轮询限速至500ms，避免连接期间100ms周期持续发I2C；配置请求会自动合并。 */
    if (cmd & (SW6306_CMD_PROTOCOL | SW6306_CMD_PORT_QC)) {
        static TickType_t s_last_safe_apply_check;
        TickType_t now = xTaskGetTickCount();
        uint16_t pending = cmd & (SW6306_CMD_PROTOCOL | SW6306_CMD_PORT_QC);
        if ((uint32_t)(now - s_last_safe_apply_check) < pdMS_TO_TICKS(500U)) {
            retry |= pending;
            cmd &= (uint16_t)~pending;
        } else {
            s_last_safe_apply_check = now;
            if (SW6306_TransportPortsIdle() == 0U) {
                retry |= pending;
                cmd &= (uint16_t)~pending;
            }
        }
    }

    /* 仅在C1完全断开时更新DRP/Source-only/Sink-only以及CC驱动。
     * A1与WLED独占A2不阻塞C1角色切换；请求在未满足条件前保留。 */
    if (cmd & SW6306_CMD_C1_ROLE) {
        static TickType_t s_last_c1_role_check;
        TickType_t now = xTaskGetTickCount();
        if ((uint32_t)(now - s_last_c1_role_check) < pdMS_TO_TICKS(500U)) {
            retry |= SW6306_CMD_C1_ROLE;
        } else {
            s_last_c1_role_check = now;
            if (SW6306_C1PortIdle() != 0U) {
                SW6306_C1RoleSet(SW6306_C1InputEnable, SW6306_C1OutputEnable);
            } else {
                retry |= SW6306_CMD_C1_ROLE;
            }
        }
    }

    if (cmd & SW6306_CMD_PROTOCOL) {
        SW6306_ProtocolEnable(SW6306_PROTO_PD,    SW6306_PROTO_DIR_SOURCE, SW6306_AlgoConfig.pd_out);
        SW6306_ProtocolEnable(SW6306_PROTO_PD,    SW6306_PROTO_DIR_SINK,   SW6306_AlgoConfig.pd_in);
        SW6306_PDSourceYieldSet(SW6306_AlgoConfig.pd_to_scp,
                                SW6306_AlgoConfig.pd_to_vooc, SW6306_AlgoConfig.pd_to_ufcs);
        SW6306_PPSEnable(SW6306_PPS_1, SW6306_AlgoConfig.pps1);
        SW6306_PPSEnable(SW6306_PPS_3, SW6306_AlgoConfig.pps3);
        SW6306_ProtocolEnable(SW6306_PROTO_QC,    SW6306_PROTO_DIR_SOURCE, SW6306_AlgoConfig.qc);
        SW6306_ProtocolEnable(SW6306_PROTO_FCP,   SW6306_PROTO_DIR_SOURCE, SW6306_AlgoConfig.fcp);
        SW6306_ProtocolEnable(SW6306_PROTO_AFC,   SW6306_PROTO_DIR_SOURCE, SW6306_AlgoConfig.afc_out);
        SW6306_ProtocolEnable(SW6306_PROTO_AFC,   SW6306_PROTO_DIR_SINK,   SW6306_AlgoConfig.afc_in);
        SW6306_SCPSourceSet(SW6306_AlgoConfig.hvscp_out, SW6306_AlgoConfig.lvscp_out);
        SW6306_ProtocolEnable(SW6306_PROTO_SCP,   SW6306_PROTO_DIR_SINK,   SW6306_AlgoConfig.scp_in);
        SW6306_ProtocolEnable(SW6306_PROTO_PE,    SW6306_PROTO_DIR_SOURCE, SW6306_AlgoConfig.pe);
        SW6306_ProtocolEnable(SW6306_PROTO_SFCP,  SW6306_PROTO_DIR_SOURCE, SW6306_AlgoConfig.sfcp);
        SW6306_ProtocolEnable(SW6306_PROTO_VOOC,  SW6306_PROTO_DIR_SOURCE, SW6306_AlgoConfig.vooc_out);
        SW6306_ProtocolEnable(SW6306_PROTO_VOOC,  SW6306_PROTO_DIR_SINK,   SW6306_AlgoConfig.vooc_in);
        SW6306_ProtocolEnable(SW6306_PROTO_SVOOC, SW6306_PROTO_DIR_SOURCE, SW6306_AlgoConfig.svooc);
        SW6306_ProtocolEnable(SW6306_PROTO_UFCS,  SW6306_PROTO_DIR_SOURCE, SW6306_AlgoConfig.ufcs_out);
        SW6306_ProtocolEnable(SW6306_PROTO_UFCS,  SW6306_PROTO_DIR_SINK,   SW6306_AlgoConfig.ufcs_in);
    }

    if (cmd & SW6306_CMD_PORT_QC) {
        SW6306_PortFastChargeSet(SW6306_PORT_C1, SW6306_PORT_DIR_IN, SW6306_PortC1InFast);
        SW6306_PortFastChargeSet(SW6306_PORT_C1, SW6306_PORT_DIR_OUT, SW6306_PortC1OutFast);
        SW6306_PortFastChargeSet(SW6306_PORT_A1, SW6306_PORT_DIR_OUT, SW6306_PortA1OutFast);
    }
    if (cmd & SW6306_CMD_POWER) {
        SW6306_SetMaxOutputPower((uint8_t)SW6306_AlgoConfig.output_power_w);
        uint8_t input_w = (uint8_t)SW6306_AlgoConfig.input_power_w;
        if (s_special_mode == SW6306_SPECIAL_SLOW_CHARGE) {
            input_w = (uint8_t)((input_w + 1U) / 2U);
        }
        SW6306_SetMaxInputPower(input_w);
    }

    if (cmd & SW6306_CMD_LOW_CURRENT) {
        SW6306_SetLowCurrentMode(s_special_mode == SW6306_SPECIAL_LOW_CURRENT);
        s_lc_verify_pending = 1U;
    }
    /* 仅C2无连接器需固定移除；A2由WLED状态机独占控制。 */
    if (cmd & SW6306_CMD_UNUSED_REMOVE) SW6306_PortC2Remove();
    if (cmd & SW6306_CMD_LEARN_ENABLE) {
        SW6306_CapacityLearningSet(1U);
    }

    if (cmd & SW6306_CMD_LEARN_REARM) {
        SW6306_CapacityLearningRearm();
    }

    if (cmd & SW6306_CMD_RECORD_FACTORY) {
        float wh = SW6306_ReadMaxEnergy_mWh() / 1000.0f;
        if (wh > 0.1f) {
            nvm_set_factory_capacity_wh(wh);
        } else {
            retry |= SW6306_CMD_RECORD_FACTORY;
        }
    }

    if (cmd & SW6306_CMD_PPS_BROADCAST) {
        SW6306_PPSBroadcast();
    }
    if (cmd & SW6306_CMD_UFCS_BROADCAST) {
        SW6306_UFCSBroadcast();
    }

    /* 真实A1用户命令与WLED假A2命令单独锁存、统一串行执行，不再相互移交所有权。 */
    taskENTER_CRITICAL();
    a1_event = s_a1_port_request;
    a2_event = s_a2_port_request;
    s_a1_port_request = s_a2_port_request = 0U;
    taskEXIT_CRITICAL();
    if (a1_event == 1U) SW6306_PortA1Insert();
    else if (a1_event == 2U) SW6306_PortA1Remove();
    if (a2_event == 1U) SW6306_PortA2Insert();
    else if (a2_event == 2U) SW6306_PortA2Remove();

    if (cmd & (SW6306_CMD_FORCE_OFF | SW6306_CMD_C1_REMOVE | SW6306_CMD_C1_INSERT)) {
        SW6306_AlgoResetAutoOffTimer();
        if (cmd & SW6306_CMD_FORCE_OFF) {
            if (s_special_mode != SW6306_SPECIAL_NONE) {
                s_special_mode = SW6306_SPECIAL_NONE;
                sw6306_algo_set_command(SW6306_CMD_POWER | SW6306_CMD_LOW_CURRENT);
            }
            SW6306_ForceOff();
        } else if (cmd & SW6306_CMD_C1_REMOVE) {
            SW6306_PortC1Remove(); /* C1 Source才生效，不关闭A1/WLED */
            if (s_special_mode == SW6306_SPECIAL_LOW_CURRENT &&
                SW6306_IsPortA1ON() == 0U) {
                s_special_mode = SW6306_SPECIAL_NONE;
                sw6306_algo_set_command(SW6306_CMD_POWER | SW6306_CMD_LOW_CURRENT);
            }
        } else {
            SW6306_PortC1Insert(); /* 仅C1为Source时有效；正常CC插拔仍由芯片自治 */
        }
    }
    /* 运输请求必须由SW6306任务在真实端口状态刷新后确认；不能仅凭UI镜像。
     * WLED仍在工作时即使USB口未连接，也拒绝进入Standby。 */
    if (cmd & SW6306_CMD_TRANSPORT) {
        if (WLED_AlgoMeterBusy() == 0U && SW6306_TransportPortsIdle() != 0U) {
            s_transport_denied = 0U;
            pm_api_enter_transport_mode();
        } else {
            s_transport_denied = 1U;
        }
    }
    sw6306_algo_restore_commands(retry);
}

void SW6306_AlgoOnDriverReinitialized(void)
{
    /* Driver Init 恢复编译期默认值：重新应用当前配置并确保容量学习开启，
     * 但仍不清 LEARN_END；若已有 DONE，下一次 AlgoUpdate 会消费并 re-arm。 */
    SW6306_AlgoInvalidateDischargeSession();
    s_learn_state = SW6306_LEARN_ST_UNKNOWN;
    s_load_phase = 0U;
    s_capacity_cycle = 1U;
    SW6306_AlgoResetAutoOffTimer();
    s_a1_auto_off = 0xFFU;
    s_lc_verify_pending = s_lc_retry_count = 0U;
    /* 芯片独立复位后旧的W1C边沿及充满/UVLO关断状态不再可靠；
     * 清判定状态，但保留RAM最近故障和累计故障次数。 */
    s_fault_seen_seq = 0U;
    s_fault_prev_events = s_fault_prev_active = s_fault_prev_full = 0U;
    s_fault_prev_details = 0U;
    s_full_stop_latched = s_uvlo_stop_latched = 0U;
    sw6306_algo_set_command(SW6306_CMD_PROTOCOL |
                            SW6306_CMD_POWER |
                            SW6306_CMD_LEARN_ENABLE |
                            SW6306_CMD_LOW_CURRENT |
                            SW6306_CMD_PORT_QC |
                 SW6306_CMD_C1_ROLE |
                            SW6306_CMD_UNUSED_REMOVE);
}
/*************************** SW6306 配置应用算法结束 ****************************/

/***************************** UI/菜单请求接口开始 ******************************/
void SW6306_AlgoRequestProtocolApply(void)
{
    sw6306_algo_set_command(SW6306_CMD_PROTOCOL);
}

void SW6306_AlgoRequestPPSBroadcast(void)
{
    sw6306_algo_set_command(SW6306_CMD_PPS_BROADCAST);
}

void SW6306_AlgoRequestUFCSBroadcast(void)
{
    sw6306_algo_set_command(SW6306_CMD_UFCS_BROADCAST);
}

void SW6306_AlgoRequestC1RoleApply(void)
{
    sw6306_algo_set_command(SW6306_CMD_C1_ROLE);
}

void SW6306_AlgoRequestPortFastChargeApply(void)
{
    sw6306_algo_set_command(SW6306_CMD_PORT_QC);
}

void SW6306_AlgoRequestPowerApply(void)
{
    sw6306_algo_set_command(SW6306_CMD_POWER);
}

void SW6306_AlgoRequestTransportMode(void)
{
    s_transport_denied = 0U;
    sw6306_algo_set_command(SW6306_CMD_TRANSPORT);
}

/* PM已阻止普通I2C工作线程且排空总线后的最后安全复核；
 * 检测到插拔、WLED活动或I2C读取失败时不得进入Standby。 */
void SW6306_AlgoNotifyTransportDenied(void)
{
    s_transport_denied = 1U; /* PM无法排空总线时不可再访问SW6306，仅通知UI */
}

uint8_t SW6306_AlgoTransportFinalCheck(void)
{
    if (WLED_AlgoMeterBusy() != 0U || SW6306_TransportPortsIdle() == 0U) {
        s_transport_denied = 1U;
        return 0U;
    }
    return 1U;
}

uint8_t SW6306_AlgoTakeTransportDenied(void)
{
    uint8_t denied;
    taskENTER_CRITICAL();
    denied = s_transport_denied;
    s_transport_denied = 0U;
    taskEXIT_CRITICAL();
    return denied;
}

void SW6306_AlgoRequestA2PortEvent(uint8_t insert)
{
    taskENTER_CRITICAL();
    s_a2_port_request = (insert != 0U) ? 1U : 2U;
    taskEXIT_CRITICAL();
}

void SW6306_AlgoRequestA1PortEvent(uint8_t insert)
{
    taskENTER_CRITICAL();
    s_a1_port_request = (insert != 0U) ? 1U : 2U;
    taskEXIT_CRITICAL();
}

void SW6306_AlgoRequestC1Insert(void)
{
    sw6306_algo_set_command(SW6306_CMD_C1_INSERT);
}

void SW6306_AlgoRequestC1Remove(void)
{
    sw6306_algo_set_command(SW6306_CMD_C1_REMOVE);
}

void SW6306_AlgoRequestForceOff(void)
{
    sw6306_algo_set_command(SW6306_CMD_FORCE_OFF);
}

void SW6306_AlgoRequestSpecialToggle(void)
{
    taskENTER_CRITICAL();
    s_special_toggle_req ^= 1U;
    taskEXIT_CRITICAL();
}

void SW6306_AlgoRequestRecordFactoryCapacity(void)
{
    sw6306_algo_set_command(SW6306_CMD_RECORD_FACTORY);
}

void SW6306_AlgoRequestReinit(void)
{
    sw6306_algo_set_command(SW6306_CMD_REINIT);
}
/***************************** UI/菜单请求接口结束 ******************************/

/************************** SOH / 统计结果读取算法开始 **************************/
/* SOH 使用 SW6306 最近一次学习得到的满能量与 NVM 中手动记录的出厂基准相比；
 * EFC 则直接读取每个放电 session 累加后的 NVM 值。 */
float SW6306_AlgoGetSOHPercent(void)
{
    float factory_wh = nvm_get_factory_capacity_wh();

    if (!nvm_is_valid() || factory_wh <= 0.1f) return 0.0f;
    return SW6306_ReadMaxEnergy_mWh() / (factory_wh * 1000.0f) * 100.0f;
}

float SW6306_AlgoGetEquivalentCycles(void)
{
    return nvm_is_valid() ? nvm_get_equivalent_cycles() : 0.0f;
}

uint8_t SW6306_AlgoDischargeSessionActive(void)
{
    return s_session.active;
}
/************************** SOH / 统计结果读取算法结束 **************************/

/************************ SW6306 低功耗回调算法开始 ***************************/
/* DeepSleep前让SW6306进入LP；按键或VBUS事件仍可经IRQ唤醒MCU。
 * resume只退出LP并解锁，不生成CLICK短按（否则Pickup空口会开启A1/5V）；
 * 若器件状态已失效则重新Init，并通知算法层重新应用当前配置。 */
void SW6306_AlgoPmSuspend(void *ctx)
{
    (void)ctx;

    if (pm_api_transport_mode_requested() != 0U) {
        /* 新硬件IO控制外部断电锁存：仅置SW6306 IO高电平，随后将立即失电。
         * 不再发送ForceOff/LPSet；其余I2C设备应先完成suspend。 */
        SW6306_IO1Set(1U);
    } else {
        SW6306_LPSet();
    }
}

void SW6306_AlgoPmResume(void *ctx)
{
    (void)ctx;

    /* 失败不能拿旧initialized镜像继续轮询；由SW6306_task再尝试Init。 */
    if (SW6306_WakeAndUnlock() == 0U) return;
    if (SW6306_IsInitialized() == 0U) {
        SW6306_Init();
        if (SW6306_IsInitialized() != 0U) {
            SW6306_AlgoOnDriverReinitialized();
        }
    }
}
/************************ SW6306 低功耗回调算法结束 ***************************/
