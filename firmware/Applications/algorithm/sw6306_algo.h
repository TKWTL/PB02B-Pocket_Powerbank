/*
 * sw6306_algo.h - SW6306 application policy/state machines
 *
 * No task is created here. Normal register writes are serialized by SW6306_task;
 * pm_device may call the dedicated suspend/resume hooks during the bus-safe PM window.
 */
#ifndef SW6306_ALGO_H
#define SW6306_ALGO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t pd_out;
    uint8_t pd_in;
    uint8_t pd_to_scp;
    uint8_t pd_to_vooc;
    uint8_t pd_to_ufcs;
    uint8_t pps1;
    uint8_t pps3;
    uint8_t qc;
    uint8_t fcp;
    uint8_t afc_out;
    uint8_t afc_in;
    uint8_t hvscp_out;
    uint8_t lvscp_out;
    uint8_t scp_in;
    uint8_t pe;
    uint8_t sfcp;
    uint8_t vooc_out;
    uint8_t vooc_in;
    uint8_t svooc;
    uint8_t ufcs_out;
    uint8_t ufcs_in;

    int32_t output_power_w;
    int32_t input_power_w;
} sw6306_algo_config_t;

extern sw6306_algo_config_t SW6306_AlgoConfig;

#define SW6306_ALGO_LOAD_STEP_MS 100U

/* RAM-only low-current policy: default 80mA threshold.
 * 空闲超时改为编译期宏，定义在 sw6306_algo.c 内（退出判据与剩余时间显示
 * 必须始终一致，故不做成可改的 RAM 变量）。 */
extern uint16_t SW6306_LowCurrentThreshold_mA;
/* MCU 按 BUS 总电流判断普通空载，默认 60s、12mA。 */
extern int32_t SW6306_AutoOffTimeIndex;
extern int32_t SW6306_AutoOffThreshold_mA;
/* 端口快充能力（PORTQC）：不能用于断开5V，1=允许快充。 */
extern uint8_t SW6306_PortC1InFast, SW6306_PortC1OutFast, SW6306_PortA1OutFast;
/* C1充放电角色使能：0禁止、1允许；在C1脱离后应用。 */
extern uint8_t SW6306_C1InputEnable, SW6306_C1OutputEnable;
void SW6306_AlgoResetAutoOffTimer(void);
typedef enum {
    SW6306_SPECIAL_NONE = 0,
    SW6306_SPECIAL_LOW_CURRENT,
    SW6306_SPECIAL_SLOW_CHARGE
} sw6306_special_mode_t;

void SW6306_AlgoInit(void);

/* SW6306_task只负责周期调度；具体Load分组与周期由algo持有。
 * Step: 100ms调用一次，ADC/Status/Port/Power约500ms一轮，Capacity约1s一轮。
 * All: 唤醒预取等场景强制刷新全部镜像。 */
void SW6306_AlgoLoadStep(uint8_t adc_ready);
void SW6306_AlgoLoadAll(void);

/* 由容量Load路径在获得fresh Capacity镜像后调用。 */
void SW6306_AlgoUpdate(void);
void SW6306_TaskRequestService(void);
void SW6306_AlgoProcessCommands(void);
void SW6306_AlgoService(uint8_t periodic, uint8_t adc_ready);
void SW6306_AlgoInvalidateDischargeSession(void);

/* Latest fault + count only (RAM); no history browsing, RTC or NVM. */
typedef struct {
    uint8_t code;       /* E01..E13; 0 = no fault */
    uint8_t severity;   /* 0 = none, 1 = info, 2 = warning, 3 = critical */
    uint8_t active;     /* 0x18[7:6] current shutdown, not historical cause */
    uint16_t count;     /* Number of observed distinct fault events, saturating */
    uint8_t event0, system, discharge, charge, extra; /* last raw snapshot */
} sw6306_fault_view_t;
typedef struct {
    uint8_t code;       /* E01..E13故障；N01..N04使用100..103：学习/保留/充满/UVLO */
    uint8_t severity;
} sw6306_notice_t;
void SW6306_AlgoGetFaultView(sw6306_fault_view_t *out);
uint8_t SW6306_AlgoTakeNotice(sw6306_notice_t *out);
const char *SW6306_AlgoNoticeText(uint8_t code);
void SW6306_AlgoOnDriverReinitialized(void);  /* SW6306_task: 重新应用算法层配置 */

/* pm_device callbacks：SW6306低功耗/恢复策略由算法层统一持有。 */
void SW6306_AlgoPmSuspend(void *ctx);
void SW6306_AlgoPmResume(void *ctx);

/* UI/menu thread: RAM-only requests; no I2C. */
void SW6306_AlgoRequestProtocolApply(void);
void SW6306_AlgoRequestPPSBroadcast(void);
void SW6306_AlgoRequestUFCSBroadcast(void);
void SW6306_AlgoRequestPowerApply(void);
void SW6306_AlgoRequestPortFastChargeApply(void);
void SW6306_AlgoRequestC1RoleApply(void);
void SW6306_AlgoRequestRecordFactoryCapacity(void);
void SW6306_AlgoRequestReinit(void); /* 手动恢复移动电源配置默认值，再清初始化标志 */
void SW6306_AlgoRequestSpecialToggle(void);
void SW6306_AlgoRequestTransportMode(void); /* 异步检查端口后才提交PM运输请求 */
uint8_t SW6306_AlgoTakeTransportDenied(void); /* UI取拒绝事件一次 */
uint8_t SW6306_AlgoTransportFinalCheck(void); /* PM总线排空后运输模式最终复核 */
void SW6306_AlgoNotifyTransportDenied(void); /* 失败路径不触及I2C，仅提示 */
void SW6306_AlgoRequestA1PortEvent(uint8_t insert); /* 真实A1人工命令，不再与WLED共享 */
void SW6306_AlgoRequestA2PortEvent(uint8_t insert); /* WLED独占A2假插入/移除 */
void SW6306_AlgoRequestC1Insert(void);
void SW6306_AlgoRequestC1Remove(void);
void SW6306_AlgoRequestForceOff(void);

/* Read-only derived state for UI. */
float SW6306_AlgoGetSOHPercent(void);
float SW6306_AlgoGetEquivalentCycles(void);
uint8_t SW6306_AlgoDischargeSessionActive(void);
sw6306_special_mode_t SW6306_AlgoGetSpecialMode(void);

/* 小电流模式下，距离"因空闲而自动退出该模式"还剩多少毫秒。
 * 返回 0 = 当前不在小电流模式（或已满足退出条件/正在充电）。
 * 供主界面与放电 ETA 取较小值一起显示：小电流模式的倒计时通常比
 * 电池剩余放电时间短得多，用户真正关心的是前者。 */
uint32_t SW6306_AlgoGetLowCurrentRemainingMs(void);

#ifdef __cplusplus
}
#endif

#endif /* SW6306_ALGO_H */
