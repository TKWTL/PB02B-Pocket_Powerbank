#include "watchdog.h"
#include "applications.h"
#include "wk_system.h"

typedef struct {
    uint32_t last, count, max_interval, misses, stack_free, started, max_service;
} worker_stats_t;
static volatile worker_stats_t stats[WD_COUNT];
static uint32_t startup, pm_transition, ui_last_blocked;
static uint8_t pm_extended, pm_owner, failed;
static uint32_t last_clock, last_clock_tick;
static struct {
    uint32_t magic, tick, expired, bus, phase;
} volatile trace __attribute__((section(".noinit")));

void Watchdog_BootReport(uint8_t watchdog_reset)
{
    if (watchdog_reset && trace.magic == 0x57445731U)
        USART_Printf("[WWDT] tick=%lu expired=%lx bus=%lu phase=%lu\r\n",
                     (unsigned long)trace.tick, (unsigned long)trace.expired,
                     (unsigned long)trace.bus, (unsigned long)trace.phase);
    trace.magic = 0;
}

void Watchdog_Init(void)
{
    startup = last_clock_tick = xTaskGetTickCount();
    last_clock = wk_timebase_get();
    debug_apb1_periph_mode_set(DEBUG_WWDT_PAUSE, TRUE);
    crm_periph_lowpower_mode_enable(CRM_WWDT_PERIPH_LOWPOWER, TRUE);
    trace.tick = startup;
    trace.expired = trace.phase = trace.bus = 0;
    trace.magic = 0x57445731U;
    wwdt_enable(0x7f);
}

void Watchdog_StartService(wd_task_t task)
{
    stats[task].started = xTaskGetTickCount();
}

void Watchdog_Report(wd_task_t task)
{
    uint32_t now = xTaskGetTickCount();
    volatile worker_stats_t *s = &stats[task];
    uint32_t service = now - s->started;
    if (service > s->max_service) s->max_service = service;
    uint32_t interval = now - s->last;
    if (s->count && interval > s->max_interval) s->max_interval = interval;
    if (s->count && interval > (task == WD_BUTTON ? 100U : 500U)) ++s->misses;
    s->last = now;
    if ((s->count++ & 127U) == 0U) s->stack_free = uxTaskGetStackHighWaterMark(NULL);
    if (task == WD_PM) pm_extended = 0U;
}

static uint32_t expired_workers(void)
{
    uint32_t now = xTaskGetTickCount(), expired = 0;
    for (unsigned i = 0; i < WD_COUNT; ++i) {
        if (i == WD_UI && pm_api_ui_should_block()) {
            ui_last_blocked = now;
            continue;
        }
        uint32_t limit = i == WD_BUTTON ? 100U : 500U;
        uint32_t last = stats[i].last;
        if (!stats[i].count) { last = startup; limit = 3000U; }
        if (i == WD_UI && now - ui_last_blocked < now - last) last = ui_last_blocked;
        if (i == WD_PM && pm_extended) { last = pm_transition; limit = 3000U; }
        if (now - last > limit) expired |= 1U << i;
    }
    return expired;
}

static int healthy(void)
{
    uint32_t bad = expired_workers();
    uint32_t now = xTaskGetTickCount(), clock = wk_timebase_get();
    if (clock != last_clock) { last_clock = clock; last_clock_tick = now; }
    if (now - last_clock_tick > 20U) bad |= 1U << 8;
    if (I2C_LockOverdue()) bad |= 1U << 9;
    if (bad) { trace.expired |= bad; failed = 1; }
    trace.bus = I2C_GetBusState();
    trace.tick = now;
    return !failed;
}

void Watchdog_Service(void)
{
    if (pm_owner || !healthy()) return;
    if (!pm_api_sleep_gate_get()) I2C_WatchdogService();
    wwdt_counter_set(0x7f);
}

void Watchdog_PM_Transition(void)
{
    pm_transition = xTaskGetTickCount();
    pm_extended = 1U;
}

int Watchdog_PM_Begin(void)
{
    taskENTER_CRITICAL();
    if (healthy()) pm_owner = 1U;
    taskEXIT_CRITICAL();
    Watchdog_PM_Checkpoint(1);
    return pm_owner;
}

void Watchdog_PM_Checkpoint(uint8_t phase)
{
    if (pm_owner) {
        trace.phase = phase;
        wwdt_counter_set(0x7f);
    }
}

void Watchdog_PM_End(void)
{
    Watchdog_PM_Checkpoint(8);
    pm_owner = 0;
    trace.phase = 0;
}
