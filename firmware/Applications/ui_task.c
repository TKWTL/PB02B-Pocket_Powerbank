#include "framework/watchdog.h"
#include "applications.h"

#include "lvgl.h"
#include "mini_format.h"
#include "lv_port_disp.h"
#include "lv_port_indev.h"

#include "pm_api.h"           /* pm_api_lcd_blank_*（显示输出门闩） */

#include "menu.h"
#include "menu_ui.h"
#include "menu_pages.h"
#include "functions.h"   /* 主界面创建/显示 + 一次性动作函数 */
#include "algorithm/sw6306_algo.h" /* SW6306 RAM接口 */
#include "framework/mcu_adc.h" /* ADC按需请求（不在UI中操作硬件） */

static lv_obj_t *s_menu_scr;   /* 菜单屏（主界面/应用屏由菜单应用模型统一管理） */
static uint8_t s_orientation_lock;
static uint8_t s_rotate_applied_valid;
static uint8_t s_rotate_applied_flipped;
static uint8_t s_shown_valid, s_shown_menu;
static const menu_page_t *s_shown_page;
static const menu_app_t *s_shown_app;
static menu_trans_kind_t s_shown_kind;
static uint8_t s_wake_main_no_anim; /* one-shot for long-sleep lock screen */

static menu_trans_kind_t current_scene_kind(void)
{
    const menu_page_t *page = menu_current_page();
    if (!menu_is_active())
        return menu_app_active() == &menu_app_main ? MENU_TRANS_MAIN : MENU_TRANS_OTHER;
    if (!page) return MENU_TRANS_OTHER;
    return page->type == MENU_PAGE_ICON ? MENU_TRANS_ICON :
           page->type == MENU_PAGE_WORD ? MENU_TRANS_WORD : MENU_TRANS_TEXT;
}

/* 500ms UI 数据刷新：
 *  - Time 设置页非编辑态：持续从 SD3078 镜像同步年月日时分秒，秒数正常走动；
 *  - Time 编辑态：冻结页面变量，避免 RTC 周期刷新覆盖用户正在修改的值；
 *  - Status 及子页：刷新状态字符串。 */
static void status_timer_cb(lv_timer_t *t)
{
    const menu_page_t *pg;
    (void)t;

    if (!menu_is_active() || menu_ui_transition_busy()) {
        return;
    }

    pg = menu_current_page();

    /* WORD_CONFIRM 在调用action前先弹出确认页；拒绝事件到达时
     * 当前已经在System父页，所以不能只检查menu_page_transport。 */
    if (SW6306_AlgoTakeTransportDenied() != 0U) {
        menu_enter_page(&menu_page_transport_denied);
        return;
    }

    if (pg == &menu_page_time) {
        if (!menu_get_state()->editing) {
            menu_time_read();
            menu_ui_redraw();
        }
        return;
    }

    if (pg != &menu_page_status &&
        pg != &menu_page_status_battery &&
        pg != &menu_page_status_accel &&
        pg != &menu_page_status_timer &&
        pg != &menu_page_status_fault &&
        pg != &menu_page_status_system) {
        return;
    }

    menu_status_refresh();
    menu_ui_redraw();
}

/* Cross-page transition commit. Called only after the old scene EXIT ends.
 * Load the new screen before freeing the former application's active LVGL
 * root. This also covers Main -> menu without deleting the visible screen. */
static void menu_redraw_commit_impl(uint8_t animate)
{
    const menu_app_t *app = menu_app_active();
    uint8_t next_menu = menu_is_active();
    menu_trans_kind_t next_kind = current_scene_kind();

    if (next_menu) {
        lv_screen_load(s_menu_scr);
        menu_ui_transition_reset_page();
        menu_ui_redraw();
    } else if (app && app->activate) {
        /* Root Return can re-enter Main after its prior screen was freed.
         * create() is idempotent for this app. */
        if (app == &menu_app_main && app->create) app->create();
        app->activate();
        menu_ui_redraw();
    }
    if (s_shown_valid && !s_shown_menu && s_shown_app &&
        (next_menu || s_shown_app != app) && s_shown_app->destroy)
        s_shown_app->destroy();

    s_shown_menu = next_menu;
    s_shown_page = next_menu ? menu_current_page() : NULL;
    s_shown_app = next_menu ? NULL : app;
    s_shown_kind = next_kind;
    s_shown_valid = 1U;
    lv_obj_invalidate(lv_screen_active());
    if (animate) menu_ui_transition_enter(next_kind, lv_screen_active());
}

static void menu_redraw_commit(void)
{
    menu_redraw_commit_impl(1U);
}

static void menu_redraw_handler(void)
{
    uint8_t next_menu = menu_is_active();
    const menu_page_t *next_page = next_menu ? menu_current_page() : NULL;
    const menu_app_t *next_app = next_menu ? NULL : menu_app_active();

    /* A long-sleep return to Main must bypass both EXIT and ENTER while
     * the backlight is still off. Subsequent Main->menu remains animated. */
    if (s_wake_main_no_anim && !next_menu && next_app == &menu_app_main) {
        s_wake_main_no_anim = 0U;
        menu_ui_transition_cancel();
        menu_redraw_commit_impl(0U);
        return;
    }
    /* Intra-page NEXT/PREV and value edits retain the existing animation. */
    if (menu_ui_transition_busy()) return;
    if (s_shown_valid && (s_shown_menu != next_menu ||
        (next_menu && s_shown_page != next_page) ||
        (!next_menu && s_shown_app != next_app))) {
        menu_ui_transition_exit(s_shown_kind, current_scene_kind(),
                                lv_screen_active(), menu_redraw_commit);
        return;
    }
    if (!s_shown_valid) {
        /* Boot has no old scene: don't animate a blank power-on screen. */
        if (next_menu) lv_screen_load(s_menu_scr);
        else if (next_app && next_app->activate) next_app->activate();
        menu_ui_redraw();
        s_shown_menu = next_menu;
        s_shown_page = next_menu ? next_page : NULL;
        s_shown_app = next_app;
        s_shown_kind = current_scene_kind();
        s_shown_valid = 1U;
        return;
    }
    menu_ui_redraw();
}

/* 屏幕方向 = 重力方向 AND Auto Flip 开关。
 * Auto Flip（Settings→Display→Auto Flip）默认 ON：跟随重力自动翻转；
 * 关掉则固定方向（画面永远正立，不随摆放转动）。
 * 方向未知时保持上一次的旋转，避免上电瞬间闪一下。 */
void ui_orientation_lock_set(uint8_t lock)
{
    s_orientation_lock = (lock != 0U) ? 1U : 0U;
    s_rotate_applied_valid = 0U;

    if (s_orientation_lock != 0U) {
        /* 校准/水平仪等方向敏感工具统一固定为正常方向。 */
        GC9D01_rotation(1U);
        s_rotate_applied_flipped = 0U;
        s_rotate_applied_valid = 1U;
        lv_obj_invalidate(lv_screen_active());
    }
}

static void ui_auto_rotate(void)
{
    sc7a20_orientation_t orientation;
    uint8_t flipped;

    if (s_orientation_lock != 0U) return;

    orientation = SC7A20_AlgoGetOrientation();
    if (orientation == SC7A20_ORIENT_UNKNOWN) return;

    /* 只有开关为 ON 时才跟随重力；OFF 时恒为正立方向 */
    flipped = (uint8_t)((menu_auto_flip_get() != 0U) &&
                        (orientation == SC7A20_ORIENT_FLIPPED));

    if (s_rotate_applied_valid != 0U && flipped == s_rotate_applied_flipped) return;

    /* GC9D01 的 1/3 模式均保持 160x40（横竖分辨率不变，只翻转 180°） */
    GC9D01_rotation(flipped ? 3U : 1U);
    s_rotate_applied_flipped = flipped;
    s_rotate_applied_valid = 1U;
    lv_obj_invalidate(lv_screen_active());
}

/* ==================== UI 调度（仿 MiaoUI ui_loop） ====================
 * 按键一次扫描→语义化动作→状态机路由：菜单态→菜单系统；
 * 应用态→当前激活应用（主界面）自包含处理（绘制与按键同文件）。 */

/* 当前激活应用（非菜单界面）的按键自包含处理；NULL = 无应用 */
static void (*s_app_run)(app_action_t) = NULL;

void ui_app_register(void (*run)(app_action_t))
{
    s_app_run = run;
}

/* 按键扫描 → 语义化动作（一次转换，仿 MiaoUI indevScan）：
 * MENU/NEXT→单击 UP/DOWN；CONF→单击/双击/长按。
 * CONF 长按结束不在此上报，由 ui_loop 检测 HOLD→NONE 边沿产生 ENTER_HOLD_END。 */

/* 单键事件检测（CONF）：单击/双击/长按 */
static app_action_t key_event(KeyIndex_t k, app_action_t single, app_action_t dbl, app_action_t hold)
{
    if (KEY_GetClickTimes(k, 2)) { KEY_ClearEdge(k); return dbl; }
    if (Key_EdgeDetect(k) == KeyEdge_Holding) { KEY_ClearEdge(k); return hold; }
    if (KEY_GetState(k) == KeyState_LongPress) { return hold; }
    if (KEY_GetDASClick(k)) { KEY_ClearEdge(k); return single; }
    return APP_ACTION_NONE;
}

static app_action_t ui_scan_action(void)
{
    static uint8_t pwr_long_seen, conf_long_seen;
    static uint8_t pwr_pending, conf_pending;
    static uint8_t was_menu = 1U, conf_from_menu;
    static uint32_t pwr_released, conf_released;
    /* 菜单态：仅单击（导航/确认），双击/长按不进菜单。
     * Auto Flip 开着时画面会跟随重力倒过来，此时按键在视觉上左右对调：
     * 菜单里把 PREV/NEXT 互换，让"屏幕上左/上那个键"仍然是上一项。
     * 只在"当前画面确实倒着"时换 —— 关闭 Auto Flip 时固定正立，无需互换。
     * 应用态（主界面等）的 MENU/NEXT 语义是 HOME/LED，与屏幕方向无关，一律不换。 */
    if (menu_is_active()) {
        was_menu = 1U;
        pwr_pending = conf_pending = 0U;
        uint8_t flip = (s_orientation_lock == 0U) &&
                       (menu_auto_flip_get() != 0U) &&
                       (SC7A20_AlgoGetOrientation() == SC7A20_ORIENT_FLIPPED);
        if (KEY_GetDASClick(KeyIndex_MENU)) {
            KEY_ClearEdge(KeyIndex_MENU);
            return flip ? APP_ACTION_DOWN : APP_ACTION_UP;
        }
        if (KEY_GetDASClick(KeyIndex_CONF)) { KEY_ClearEdge(KeyIndex_CONF); return APP_ACTION_ENTER; }
        if (KEY_GetDASClick(KeyIndex_NEXT)) {
            KEY_ClearEdge(KeyIndex_NEXT);
            return flip ? APP_ACTION_UP : APP_ACTION_DOWN;
        }
        KEY_ClearEdge(KeyIndex_MENU);
        KEY_ClearEdge(KeyIndex_CONF);
        KEY_ClearEdge(KeyIndex_NEXT);
        return APP_ACTION_NONE;
    }

    /* 菜单CONF在Rising沿执行返回，Falling沿可能在主屏到达。
     * 丢弃这次跨页面的整次按键和连击计数，防止误判LED单击开启A1。 */
    if (was_menu) {
        was_menu = 0U;
        conf_from_menu = 1U;
        conf_pending = 0U;
        conf_long_seen = 0U;
    }
    if (conf_from_menu) {
        (void)KEY_GetClickTimes(KeyIndex_CONF, 1U);
        (void)KEY_GetClickTimes(KeyIndex_CONF, 2U);
        KEY_ClearEdge(KeyIndex_CONF);
        conf_pending = 0U;
        if (KEY_GetState(KeyIndex_CONF) != KeyState_ShortPress &&
            KEY_GetState(KeyIndex_CONF) != KeyState_LongPress) {
            conf_from_menu = 0U;
        }
        return APP_ACTION_NONE;
    }

    /* 主界面双击优先：单击只在500ms双击窗口结束后触发。
     * LED长按期间只发调光事件，PWR长按只发一次C1关闭事件。 */
    if (menu_app_active() == &menu_app_main) {
        if (KEY_GetDASClick(KeyIndex_MENU)) {
            KEY_ClearEdge(KeyIndex_MENU);
            pwr_pending = conf_pending = 0U;
            return APP_ACTION_UP;
        }
        uint32_t now = lv_tick_get();
        KeyEdge_t pwr_edge, conf_edge;
        if (KEY_GetClickTimes(KeyIndex_NEXT, 2U)) {
            pwr_pending = 0U;
            KEY_ClearEdge(KeyIndex_NEXT);
            return APP_ACTION_DOWN_DBL;
        }
        if (KEY_GetClickTimes(KeyIndex_CONF, 2U)) {
            conf_pending = 0U;
            KEY_ClearEdge(KeyIndex_CONF);
            return APP_ACTION_ENTER_DBL;
        }

        pwr_edge = Key_EdgeDetect(KeyIndex_NEXT);
        if (pwr_edge == KeyEdge_Rising) {
            pwr_long_seen = 0U;
            KEY_ClearEdge(KeyIndex_NEXT);
        } else if (pwr_edge == KeyEdge_Holding) {
            pwr_long_seen = 1U;
            pwr_pending = 0U;
            KEY_ClearEdge(KeyIndex_NEXT);
            return APP_ACTION_DOWN_HOLD;
        } else if (pwr_edge == KeyEdge_Falling) {
            KEY_ClearEdge(KeyIndex_NEXT);
            if (!pwr_long_seen) {
                pwr_pending = 1U;
                pwr_released = now;
            }
            pwr_long_seen = 0U;
        }

        conf_edge = Key_EdgeDetect(KeyIndex_CONF);
        if (conf_edge == KeyEdge_Rising) {
            conf_long_seen = 0U;
            KEY_ClearEdge(KeyIndex_CONF);
        } else if (conf_edge == KeyEdge_Holding) {
            conf_long_seen = 1U;
            conf_pending = 0U;
            KEY_ClearEdge(KeyIndex_CONF);
        } else if (conf_edge == KeyEdge_Falling) {
            KEY_ClearEdge(KeyIndex_CONF);
            if (!conf_long_seen) {
                conf_pending = 1U;
                conf_released = now;
            }
            conf_long_seen = 0U;
        }

        if (KEY_GetState(KeyIndex_CONF) == KeyState_LongPress) return APP_ACTION_ENTER_HOLD;
        if (pwr_pending && (uint32_t)(now - pwr_released) >= 500U &&
            KEY_GetState(KeyIndex_NEXT) != KeyState_ShortPress) {
            pwr_pending = 0U;
            return APP_ACTION_DOWN;
        }
        if (conf_pending && (uint32_t)(now - conf_released) >= 500U &&
            KEY_GetState(KeyIndex_CONF) != KeyState_ShortPress) {
            conf_pending = 0U;
            return APP_ACTION_ENTER;
        }
        return APP_ACTION_NONE;
    }

    pwr_pending = conf_pending = 0U;
    if (KEY_GetDASClick(KeyIndex_MENU)) { KEY_ClearEdge(KeyIndex_MENU); return APP_ACTION_UP; }
    if (KEY_GetDASClick(KeyIndex_NEXT)) { KEY_ClearEdge(KeyIndex_NEXT); return APP_ACTION_DOWN; }
    return key_event(KeyIndex_CONF, APP_ACTION_ENTER, APP_ACTION_ENTER_DBL, APP_ACTION_ENTER_HOLD);
}

/* 统一 UI 调度：状态机路由——菜单态→菜单系统；应用态→当前应用自包含处理 */
static app_action_t s_last_action = APP_ACTION_NONE;   /* CONF 长按结束边沿检测用 */

static void ui_loop(void)
{
    app_action_t action;

    /* 只在系统信息页打开ADC周期采样请求；每次sample后硬件立即断电。 */
    mcu_adc_set_active(menu_is_active() &&
        menu_current_page() == &menu_page_status_system ? 1U : 0U);

    /* Consume key edges but freeze all user navigation during EXIT/ENTER. */
    if (menu_ui_transition_busy()) {
        (void)ui_scan_action();
        s_last_action = APP_ACTION_NONE;
        return;
    }
    menu_process();
    action = ui_scan_action();

    /* CONF 长按结束边沿：上次 ENTER_HOLD、本次非 ENTER_HOLD（HOLD→NONE）→ ENTER_HOLD_END */
    if (!menu_is_active() && s_app_run) {
        if (s_last_action == APP_ACTION_ENTER_HOLD && action != APP_ACTION_ENTER_HOLD) {
            s_app_run(APP_ACTION_ENTER_HOLD_END);
        }
    }
    s_last_action = action;

    if (action == APP_ACTION_NONE) {
        return;
    }
    if (menu_is_active()) {
        menu_handle(action);
    } else if (s_app_run) {
        s_app_run(action);
    }
}

/* SW6306任务只提供RAM通知；LVGL必须由UI线程独占调用。
 * 熄屏时不消费通知也不主动唤醒，恢复显示后再展示最新一条。 */
static void ui_fault_notice_tick(void)
{
    sw6306_notice_t notice;
    char code[16];
    if (pm_api_ui_should_block() || menu_ui_transition_busy()) return;
    if (!SW6306_AlgoTakeNotice(&notice)) return;
    /* 与PB10A保持E(异常)/N(通知)编号分离；通知标题和内容跟随菜单语言。
     * N01容量学习、N02保留、N03充满、N04放电UVLO。
     * 真实E13仍代表未知放电/充电保护，不再把正常充满误报为故障。 */
    mini_snprintf(code, sizeof(code), "%c%02u %s",
                  notice.code >= 100U ? 'N' : 'E',
                  (unsigned)(notice.code >= 100U ? notice.code - 99U : notice.code),
                  menu_tr(notice.severity >= 3U ? "FAULT" :
                          notice.severity == 2U ? "WARNING" : "INFO"));
    menu_ui_toast_show(code, menu_tr(SW6306_AlgoNoticeText(notice.code)),
                       notice.severity >= 3U ? 4000U : 2500U, notice.severity);
}

/* 按键扫描节拍（10ms）：空回调 LVGL 定时器。
 * 作用：让 lv_timer_handler() 始终返回 ~10ms（取未暂停定时器最小剩余时间），
 * 使 ui_loop 的按键扫描稳定在 10ms，不被主界面 500ms 定时器拖慢。
 * 否则扫描周期 ≈ 500ms：单击 Rising（10ms 窗口）丢失、双击 MultiClick
 * （500ms 窗口）被清零 → 双击失效。回调本身无事可做，仅提供节拍。 */
static void ui_scan_tick_cb(lv_timer_t *t)
{
    (void)t;
}

/* 只消费成功读取的端口快照，并逐口检测插入边沿。
 * 与长休眠唤醒相同，只临时隐藏菜单，不打断工具/游戏应用。 */
static void ui_port_auto_home_tick(void)
{
    static uint32_t last_seq;
    static uint8_t last_ports;
    uint32_t seq = SW6306_PortReadSequence();
    uint8_t ports, inserted;

    if (!SW6306_IsInitialized() || seq == last_seq) return;
    if (menu_ui_transition_busy() && !pm_api_lcd_blank_get()) return;
    ports = SW6306_ReadExternalPortMask();
    inserted = last_seq != 0U && (ports & (uint8_t)~last_ports) != 0U;
    last_seq = seq;
    last_ports = ports;

    if (inserted && menu_port_auto_home_get() && menu_is_active()) {
        if (pm_api_lcd_blank_get()) s_wake_main_no_anim = 1U;
        menu_show_main_locked();
    }
}

void ui_task(void *pvParameters)
{
    (void)pvParameters;
    lv_init();

    /* 开机：LCD VDD 由 PA1~PA7 七脚并联供电，必须先上电（内部含 5ms 稳定等待），
     * 再让驱动发复位/初始化命令。 */
    GC9D01_PowerRailSet(1);

    lv_port_disp_init();

    /* 开机同样要走"刷帧 → DISPON → 背光"这条路径：
     * GC9D01_Init() 不自带 DISPON(0x29)，若这里不置门闩，面板会永远停在 DISPOFF
     * （表现就是背光亮着、画面永不更新）。置 1 后由主循环的"显示输出门闩"块统一收尾。 */
    pm_api_lcd_blank_set(1U);

    lv_port_indev_init();
    menu_init();
    s_menu_scr = menu_ui_create();
    menu_set_redraw_cb(menu_redraw_handler);
    menu_app_enter(&menu_app_main);
    menu_backlight_apply();
    lv_timer_create(status_timer_cb, 500, NULL);
    lv_timer_create(ui_scan_tick_cb, 10, NULL);

    while (1) {
        /* 低功耗阻塞：PM 未回到 RUN（休眠/睡眠准备/运输模式）时主动让出 CPU。
         * 5ms 粒度：原来 100ms 一次会让"解除阻塞→开背光"平均多等 50ms、最坏 100ms，
         * 把 LCD 自己的时序完全掩盖掉。数据新鲜度不再参与阻塞（见 pm_api_ui_should_block）。 */
        uint8_t woke = 0;
        while (pm_worker_gated(PM_UI) || pm_api_ui_should_block()) {
            Watchdog_Report(WD_UI);
            Watchdog_StartService(WD_UI);
            vTaskDelay(pdMS_TO_TICKS(5));
            woke = 1;
        }

        if (woke != 0U) {
            uint32_t wake_home_sec = menu_wake_home_after_sec();

            /* 长时间DeepSleep后表现成“锁屏”：仅临时显示主屏，不清原菜单的
             * page/stack/index；用户按MENU/PREV即可回到睡前页面。 */
            if (menu_is_active() && wake_home_sec != 0xFFFFFFFFUL &&
                pm_api_get_last_sleep_seconds() >= wake_home_sec) {
                s_wake_main_no_anim = 1U;
                menu_show_main_locked();
            }

            /* 画面与背光统一由下方"显示输出门闩"处理：
             * 不依赖本分支是否被执行（PM 可能在 ui_task 下次检查前就回到 RUN）。 */
            continue;
        }

        ui_port_auto_home_tick();

        /* ── 显示输出门闩 ──────────────────────────────────────────────────────
         * 睡前面板被 DISPOFF（并置门闩），这里在"PM 已回到 RUN"后统一收尾：
         *   ① lv_timer_handler()：让 LVGL 定时器把该失效的区域标脏
         *   ② lv_refr_now(NULL)：同步刷新，disp_flush() 内部等 DMA 发完 → 新帧真进 GRAM
         *   ③ DISPON：此刻才让面板开始扫描输出，它锁存到的第一帧就是新画面
         *   ④ 开背光
         * 顺序不能换：DISPON 早于 GRAM 更新 → 面板会先输出睡前那帧（偶发闪旧画面）。
         * 也不能依赖上面的 woke 分支：PM 可能在其之前就回到 RUN。 */
        if (pm_api_lcd_blank_get() != 0U) {
            lv_timer_handler();
            /* LCD断电后GRAM丢失，必须全部重绘而非仅处理原有脏区。 */
            lv_obj_invalidate(lv_screen_active());
            lv_refr_now(NULL);
            GC9D01_DisplayPower(1);
            menu_backlight_apply();
            pm_api_lcd_blank_set(0U);
        }

        Watchdog_StartService(WD_UI);
        ui_loop();
        ui_fault_notice_tick();
        ui_auto_rotate();

        uint32_t t = lv_timer_handler();
        if (t == LV_NO_TIMER_READY) {
            t = LV_DEF_REFR_PERIOD;
        }
        /* 按键防双读已改由 ui_scan_action 消费 Rising 边沿（KEY_ClearEdge），
         * 此处无需人为延长循环间隔（会错过 Rising 导致吞键）。 */
        Watchdog_Report(WD_UI);
        vTaskDelay(pdMS_TO_TICKS(t));
    }
}
