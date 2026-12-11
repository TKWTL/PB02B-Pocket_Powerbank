#ifndef __BSP_I2C_H__
#define __BSP_I2C_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "at32f423_wk_config.h"
/* Native BSP contract; no Workbench I2C Application Library dependency. */
typedef enum { I2C_MEM_ADDR_WIDIH_8=1, I2C_MEM_ADDR_WIDIH_16=2 } i2c_mem_address_width_type;
typedef enum { I2C_INT_MA_TX=0, I2C_INT_MA_RX=1 } i2c_mode_type;
typedef enum {
    I2C_OK=0, I2C_ERR_STEP_1, I2C_ERR_STEP_2, I2C_ERR_STEP_3,
    I2C_ERR_STEP_4, I2C_ERR_STEP_5, I2C_ERR_STEP_6, I2C_ERR_STEP_7,
    I2C_ERR_STEP_8, I2C_ERR_STEP_9, I2C_ERR_STEP_10, I2C_ERR_STEP_11,
    I2C_ERR_STEP_12, I2C_ERR_TCRLD, I2C_ERR_TDC, I2C_ERR_ADDR,
    I2C_ERR_STOP, I2C_ERR_ACKFAIL, I2C_ERR_TIMEOUT, I2C_ERR_INTERRUPT
} i2c_status_type;
typedef struct {
    i2c_type *i2cx;
    uint8_t *pbuff;
    __IO uint16_t psize, pcount;
    __IO uint32_t mode, status;
    __IO i2c_status_type error_code;
} i2c_handle_type;

typedef enum { BSP_I2C_IDLE, BSP_I2C_BUSY, BSP_I2C_ABORTING, BSP_I2C_RECOVERING, BSP_I2C_POISONED, BSP_I2C_SUSPENDED } bsp_i2c_state_t;
void I2C_Suspend(void);
void I2C_Resume(void);
int I2C_Lock(void);
void I2C_Unlock(void);
TaskHandle_t I2C_OverdueLockOwner(void);
void I2C_WatchdogService(void);
bsp_i2c_state_t I2C_GetBusState(void);
extern i2c_handle_type hi2c1;
void wk_i2c_app_init(void); /* Optional legacy hook; hi2c1 is statically bound */
i2c_status_type i2c_master_transmit(i2c_handle_type *, uint16_t, uint8_t *, uint16_t, uint32_t);
i2c_status_type i2c_master_transmit_int(i2c_handle_type *, uint16_t, uint8_t *, uint16_t, uint32_t);
i2c_status_type i2c_master_receive_int(i2c_handle_type *, uint16_t, uint8_t *, uint16_t, uint32_t);
i2c_status_type i2c_memory_write_int(i2c_handle_type *, i2c_mem_address_width_type, uint16_t, uint16_t, uint8_t *, uint16_t, uint32_t);
i2c_status_type i2c_memory_read_int(i2c_handle_type *, i2c_mem_address_width_type, uint16_t, uint16_t, uint8_t *, uint16_t, uint32_t);
void i2c_evt_irq_handler(i2c_handle_type *);
void i2c_err_irq_handler(i2c_handle_type *);
    
//启动前等待 BUSY 释放的“循环计数”上限（不是毫秒）
#ifndef BSP_I2C_START_WAIT_CNT
#define BSP_I2C_START_WAIT_CNT   200000U
#endif

//一次 I2C 会话允许的最大时间（毫秒）
#ifndef BSP_I2C_SESSION_TIMEOUT_MS
#define BSP_I2C_SESSION_TIMEOUT_MS  30U
#endif

/* hi2c.status END = 1; status reset to START = 0 */
#define BSP_I2C_STATUS_END   1U
    
extern TaskHandle_t volatile i2c_wait_task;

/* I2C 故障现场（sticky）：在错误中断入口抓取，早于 BSP i2c_err_irq_handler()
 * 清标志，因此能在调试器 Watch 中看到“最初的错误现场”。复位后自动清零。
 *  - sts   : I2C1->sts（BUSERR 0x0100 / ARLOST 0x0200 / OUF 0x0400 / TMOUT 0x1000 …）
 *  - ctrl1 : 中断使能/外设使能状态；ctrl2: master/slave 与停止模式
 *  - txdt  : 出错瞬间的数据字节（常可定位“从机地址/寄存器地址”阶段）
 * 判读：BUSERR → SDA/SCL 毛刺或从机拉死；ARLOST → 单主机系统中的异常 START；
 *       OUF → 软件/ISR 响应不及（优先级或长临界区）。 */
extern volatile uint32_t i2c_fault_sts;
extern volatile uint32_t i2c_fault_ctrl1;
extern volatile uint32_t i2c_fault_ctrl2;
extern volatile uint32_t i2c_fault_txdt;
extern volatile uint32_t i2c_fault_count;

/* 最近一次事务的错误码（i2c_status_type，在总线恢复时保存）：
 * 即使错误发生在不进错误中断的路径（如库内 TDC/TCRLD 异常），也能在这里看到。 */
extern volatile uint32_t i2c_fault_code;

/* 总线恢复统计（Watch 查看）：
 *  - i2c_recover_count ：i2c_bus_recover() 执行次数（含无错误码的启动失败/超时恢复）
 *  - i2c_recover_reason：最近一次恢复原因，编码 = (原因码 << 16) | (细节 & 0xFFFF)
 *      原因码见下方 BSP_I2C_RC_* ；细节 = 库错误码或 STEP 码 */
extern volatile uint32_t i2c_recover_count;
extern volatile uint32_t i2c_recover_reason;

/* ISR 风暴判定（纯计数器，ISR 内不打印，供调试器 Watch）：
 * 一次"卡死"后若 i2c_evt_irq_cnt 疯涨、而 FreeRTOS tick 基本不动 → 中断风暴。
 * i2c_last_* 记录最近一次 ISR 现场（sts/pcount/psize/mode/error），用于判读。 */
extern volatile uint32_t i2c_evt_irq_cnt;
extern volatile uint32_t i2c_err_irq_cnt;
extern volatile uint32_t i2c_last_sts;
extern volatile uint16_t i2c_last_pcount;
extern volatile uint16_t i2c_last_psize;
extern volatile uint8_t  i2c_last_mode;
extern volatile uint32_t i2c_last_error;

#define BSP_I2C_RC_START_FAIL      1U   /* 启动失败：细节为 I2C_ERR_STEP_x（卡在 BUSYF/TDIS/TDC/STOPF…） */
#define BSP_I2C_RC_NOTIFY_TIMEOUT  2U   /* 等完成通知超时：细节为 0 */
#define BSP_I2C_RC_TRANS_ERROR     3U   /* 通知到达但事务状态异常：细节为库错误码（INTERRUPT/TDC/ACKFAIL…） */

#define BSP_I2C_RC_IDLE_BUSY       4U
#define BSP_I2C_RC_RETRY           5U
extern volatile uint32_t i2c_recover_success_count, i2c_recover_fail_count;
extern volatile uint32_t i2c_bus_clear_count, i2c_scl_stuck_count, i2c_sda_stuck_count;

void i2c_fault_capture(void);   //I2C 错误中断入口调用：抓取原始故障现场（粘滞）

/* 事务入口：整笔事务失败后自动恢复总线并重试，最多 BSP_I2C_ATTEMPTS 次。
 * 返回 I2C_OK=成功；否则为最后一次的库错误码（i2c_status_type，HAL 风格）。
 * 调用方应按返回值决定是否把对应器件置为离线，而不是假定成功。 */
i2c_status_type I2C_Transmit(uint8_t addr, uint8_t* p_buf, uint16_t len);  //发送函数
i2c_status_type I2C_RegWrite(uint8_t addr, uint8_t reg, uint8_t* p_buf, uint16_t len);//带寄存器设置的发送函数
i2c_status_type I2C_Receive(uint8_t addr, uint8_t* p_buf, uint16_t len);   //读取函数
i2c_status_type I2C_RegRead(uint8_t addr, uint8_t reg, uint8_t* p_buf, uint16_t len);//带寄存器设置的读取函数

#ifdef __cplusplus
}
#endif

#endif