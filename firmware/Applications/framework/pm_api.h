#ifndef PM_API_H
#define PM_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PM_BLOCK_SW6306_LOAD    0x01U
#define PM_BLOCK_WLED           0x02U   /* WLED 开启时阻止系统休眠 */
#define PM_BLOCK_CALIBRATION    0x04U
#define PM_BLOCK_LOW_CURRENT    0x08U /* 小电流模式阻止休眠 */
#define PM_BLOCK_DINO           0x10U /* 小恐龙游戏运行期间阻止休眠 */
#define PM_BLOCK_LEVELER        0x20U /* 水平仪运行期间阻止休眠 */

void pm_api_refresh_idle(void);
void pm_api_force_sleep(void);          /* 手动休眠：立即进入休眠流程 */
void pm_api_enter_transport_mode(void); /* 运输模式：最低功耗Standby，仅PA0/WKUP1唤醒 */
uint8_t pm_api_transport_mode_requested(void);
void pm_api_cancel_transport_mode(void); /* 安全检查拒绝时撤销锁存请求，恢复RUN */
uint32_t pm_api_get_last_sleep_seconds(void); /* 最近一次DeepSleep实际RTC时长；RTC无效返回0 */
void pm_api_set_sleep_timeout(int timeout_sec); /* 0=永久不休眠(No Auto Sleep)，>0=超时秒数 */
void pm_api_set_sleep_block(uint8_t mask, uint8_t enable);
uint8_t pm_api_ui_should_block(void);
uint8_t pm_api_is_sleeping(void);
void pm_api_set_unstable_wake(uint8_t unstable);
uint8_t pm_api_is_unstable_wake(void);

uint8_t pm_api_get_block_mask(void);

/* 数据刷新请求 / 唤醒数据就绪门闩（唤醒预取：先查后显） */
void pm_api_request_data_refresh(void);   /* 外部（EXINT 中断）：请求立即刷新数据镜像（单一 flag） */
enum { PM_SW = 1, PM_SENSOR = 2, PM_RTC = 4, PM_ALL = 7, PM_UI = 8 };
uint32_t pm_refresh_pending(uint8_t device);
void pm_refresh_done(uint8_t device, uint32_t generation, uint8_t ok);
uint8_t pm_refresh_failed(void);
int pm_worker_gated(uint8_t device);
void pm_drain_nvm(void);
void pm_api_mark_wake_data_stale(void);   /* powerdown_task：唤醒后置数据未就绪（阻塞 UI 亮屏） */
uint8_t pm_api_wake_data_ready(void);     /* ui_task：唤醒数据是否已就绪 */

/* 睡眠总线门控：进深睡前置门控，load 类任务停止发起总线读写；
 * powerdown 等待所有总线互斥锁空闲（已发起的读写完成）后再深睡，
 * 保证深睡期间无进行中的总线传输（异步 I2C 中断不被打断，唤醒后状态干净）。 */
void pm_api_sleep_gate_set(uint8_t on);   /* on=1 睡眠门控（load 任务停止新总线读写） */
uint8_t pm_api_sleep_gate_get(void);      /* 查询睡眠门控 */
uint8_t pm_api_bus_locks_idle(void);      /* 所有总线互斥锁（I2C/SPI）空闲？ */

/* LCD 显示输出门闩：
 * 睡前把面板 DISPOFF 后置 1；ui_task 把首帧写进 GRAM、发完 DISPON 再清 0。
 * 这样"面板什么时候开始输出"与"帧是否已写好"绑定，不依赖 ui_task 的某个分支
 * 是否被执行（PM 可能在 ui_task 下一次检查前就回到 RUN）。 */
void pm_api_lcd_blank_set(uint8_t on);
uint8_t pm_api_lcd_blank_get(void);

#ifdef __cplusplus
}
#endif

#endif
