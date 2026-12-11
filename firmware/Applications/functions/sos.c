/* SOS beacon: application draws UI, the 10ms service runs PWM through wled_algo. */
#include "applications.h"
#include "lvgl.h"
#include "menu.h"

static lv_obj_t *s_sos_screen;
static lv_obj_t *s_progress_fill, *s_progress_track;
static lv_timer_t *s_progress_timer;
#define SOS_BAR_WIDTH 140

static void sos_refresh(lv_timer_t *timer)
{
    (void)timer;
    int32_t width = SOS_BAR_WIDTH * WLED_AlgoSOSProgress() / 100U;
    if (lv_obj_get_width(s_progress_fill) == width) return;
    lv_obj_set_width(s_progress_fill, width);
    lv_obj_invalidate(s_progress_track);
}

static void sos_create(void)
{
    lv_obj_t *label;
    if (s_sos_screen) return;

    s_sos_screen = lv_obj_create(NULL);
    lv_obj_set_scrollbar_mode(s_sos_screen, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_bg_color(s_sos_screen, lv_color_hex(0x101010), 0);
    lv_obj_set_style_border_width(s_sos_screen, 0, 0);
    lv_obj_set_style_pad_all(s_sos_screen, 0, 0);
    label = lv_label_create(s_sos_screen);
    lv_label_set_text(label, menu_tr("SOS ACTIVE\nAny key to stop"));
    lv_obj_set_style_text_color(label, lv_color_white(), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(label, menu_font_main(), 0);
    lv_obj_set_style_text_line_space(label, 0, 0);
    lv_obj_set_width(label, lv_pct(100));
    /* The compact CJK font can draw below its nominal line box. */
    lv_obj_set_height(label, 2 * lv_font_get_line_height(menu_font_main()) + 2);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, 1);

    s_progress_track = lv_obj_create(s_sos_screen);
    lv_obj_remove_style_all(s_progress_track);
    lv_obj_set_size(s_progress_track, SOS_BAR_WIDTH + 2, 6);
    lv_obj_set_style_bg_color(s_progress_track, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_progress_track, LV_OPA_COVER, 0);
    lv_obj_align(s_progress_track, LV_ALIGN_BOTTOM_MID, 0, -1);
    lv_obj_set_style_border_width(s_progress_track, 1, 0);
    lv_obj_set_style_border_color(s_progress_track, lv_color_white(), 0);
    lv_obj_remove_flag(s_progress_track, LV_OBJ_FLAG_SCROLLABLE);
    s_progress_fill = lv_obj_create(s_progress_track);
    lv_obj_remove_style_all(s_progress_fill);
    lv_obj_set_size(s_progress_fill, 0, 4);
    lv_obj_align(s_progress_fill, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_color(s_progress_fill, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(s_progress_fill, LV_OPA_COVER, 0);

    s_progress_timer = lv_timer_create(sos_refresh, 50U, NULL);
}

static void sos_activate(void)
{
    if (s_sos_screen) {
        lv_screen_load(s_sos_screen);
        WLED_AlgoRequestSOS(1U);
    }
}

static void sos_run(app_action_t action)
{
    if (action != APP_ACTION_NONE) {
        WLED_AlgoRequestSOS(0U);
        menu_app_exit();
    }
}

static void sos_destroy(void)
{
    WLED_AlgoRequestSOS(0U);
    if (s_progress_timer) {
        lv_timer_delete(s_progress_timer);
        s_progress_timer = NULL;
    }
    if (s_sos_screen) {
        lv_obj_delete(s_sos_screen);
        s_sos_screen = NULL;
    }
}

const menu_app_t menu_app_sos = {
    .label = "SOS",
    .create = sos_create,
    .activate = sos_activate,
    .run = sos_run,
    .destroy = sos_destroy,
};
