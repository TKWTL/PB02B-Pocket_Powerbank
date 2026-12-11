#pragma once
#include <stdint.h>
typedef enum { WD_BUTTON, WD_SW, WD_SENSOR, WD_UI, WD_LOAD, WD_PM, WD_COUNT } wd_task_t;
void Watchdog_Init(void);
void Watchdog_Service(void);
void Watchdog_StartService(wd_task_t task);
void Watchdog_EnterInit(wd_task_t task);
void Watchdog_LeaveInit(wd_task_t task);
void Watchdog_Report(wd_task_t task);
int Watchdog_PM_Begin(void);
void Watchdog_PM_Checkpoint(uint8_t phase);
void Watchdog_PM_End(void);
void Watchdog_PM_Transition(void);
void Watchdog_BootReport(uint8_t watchdog_reset);
