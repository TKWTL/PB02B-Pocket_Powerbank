/*
 * wled_algo.h - WLED application policy
 *
 * UI only sends RAM requests. button_task advances the policy and is the only
 * executor of PWM writes. Fake-A2 port commands are queued to SW6306_task; no I2C here.
 */
#ifndef WLED_ALGO_H
#define WLED_ALGO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WLED_BRIGHTNESS_MIN             4U
#define WLED_BRIGHTNESS_MAX            25U

#define WLED_NTC_OFF_C                 60
#define WLED_NTC_RECOVER_C             45
#define WLED_LIMIT_T_MIN_C              0
#define WLED_LIMIT_STEP_C               2
#define WLED_LIMIT_SENSOR_FAULT_LV     16U

#define WLED_ALGO_TICK_MS              10U
#define WLED_RAMP_TICKS                16U   /* 160ms */
/* A2独占WLED假插入；A1恢复真实VBUS插入检测，无需所有权移交。
 * 10ms状态机仅在新的PortStatus成功快照后确认，1s无响应则重试。 */
#define WLED_FAKE_A2_POST_OFF_TICKS    20U   /* PWM=0后保留200ms */
#define WLED_FAKE_A2_RETRY_TICKS      100U  /* 未确认时最多等待1s */

#ifndef WLED_DEBUG_PRINT
#define WLED_DEBUG_PRINT                1
#endif

typedef enum {
    WLED_PORT_CMD_NONE = 0,
    WLED_PORT_CMD_A2_INSERT,
    WLED_PORT_CMD_A2_REMOVE
} wled_port_cmd_t;

void WLED_AlgoInit(void);

/* UI thread: RAM-only requests. */
void WLED_AlgoRequestToggle(void);
void WLED_AlgoRequestBrightnessStep(int8_t step);
uint8_t WLED_AlgoSOSProgress(void); /* 0..100 within transmit or cooling phase */
void WLED_AlgoRequestSOS(uint8_t enable); /* overrides normal light, never restores */

/* 10ms由button_task驱动，A2事件通过SW6306任务执行。 */
void WLED_AlgoTick10ms(void);
void WLED_AlgoUpdate500ms(void);
uint8_t WLED_AlgoTakePwm(uint16_t *pwm);
wled_port_cmd_t WLED_AlgoTakePortCommand(void);

/* Read-only state for UI / PM. */
uint16_t WLED_AlgoGetBrightness(void);
uint16_t WLED_AlgoGetOutputLevel(void);
uint16_t WLED_AlgoGetPwm(void);
uint8_t WLED_AlgoIsOn(void);
uint8_t WLED_AlgoIsProtectedOff(void);
uint8_t WLED_AlgoOwnsFakeA2(void);
uint8_t WLED_AlgoMeterBusy(void); /* Includes SOS and pending fake-A2 confirmation */

#ifdef __cplusplus
}
#endif

#endif
