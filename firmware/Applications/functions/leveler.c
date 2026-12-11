/* leveler.c - iOS7风格水平仪，160x40：左102px图形、2px黑色间隔、右56px数据。
 * SC7A20仅由sensor_task读I2C，UI消费经六面校准的镜像。
 * X≈-1g：横地平线；Y≈+1g：左白右黑的竖地平线；
 * Z≈-1g：黑底白圆；Z>0：白底黑圆，重合处使用反色异或。
 */
#include "leveler.h"
#include "functions.h"
#include "applications.h"  /* 统一包含算法、驱动的已验证工程路径 */
#include "framework/pm_api.h" /* 水平仪运行期间禁止自动休眠 */
#include <math.h>
#include <string.h>

#define LEVEL_W           102
#define LEVEL_GAP         2              /* 数据区左边留2px黑色间隔 */
#define LEVEL_H           40
#define LEVEL_PERIOD_MS   40U            /* UI 25FPS，LOAD 25Hz */
#define LEVEL_R           12             /* 铅锤双圆半径12px */
#define LEVEL_PLUMB_ENTER 43.0f          /* 从水平进入铅锤：偏离Z轴<=43° */
#define LEVEL_PLUMB_EXIT  47.0f          /* 从铅锤返回水平：偏离Z轴>=47° */

static lv_obj_t *s_screen, *s_graph, *s_label[4], *s_degree;
static lv_timer_t *s_timer;
/* Horizon in doubled pixel coordinates, or the offset of the two circle centres. */
static int32_t s_nx, s_ny, s_offset;
static int16_t s_dx, s_dy;
static bool s_white_bg, s_horizon;
static char s_text[4][9] = {"X 0.00g", "Y 0.00g", "Z 0.00g", "  0.00"};
static float s_ax, s_ay, s_az;
static uint32_t s_sample_seq;
static uint8_t s_filter_samples, s_mode;
/* 0: X方向地平线；1: Y方向地平线；2: Z轴铅锤双圆
 * X/Y/Z使用实测重力向量，允许在45°切换视图。 */
static const float s_to_deg = 57.2957795f;

/* Store only the frame geometry. The SW renderer owns the refresh buffer. */
static void render_graphics(float x, float y, float z, float h, float plumb_deg)
{
    if (s_mode == 2U) {
        float gap = fminf(plumb_deg / 45.0f, 1.0f) * (4 * LEVEL_R);
        float scale = h > 0.0001f ? gap / h : 0.0f;
        s_dx = (int16_t)roundf(-y * scale);
        s_dy = (int16_t)roundf(x * scale);
        s_white_bg = z > 0.0f;
    } else {
        s_horizon = h > 0.0001f;
        if (s_horizon) {
            s_nx = (int32_t)roundf(-y / h * 32768.0f);
            s_ny = (int32_t)roundf(x / h * 32768.0f);
            s_offset = (int32_t)roundf(2.0f * 34.0f * z * 32768.0f);
        }
    }
    lv_obj_invalidate(s_graph);
}

/* Append the two edges of a half-open XOR span; clipping is done at emission. */
static void circle_edges(int *edges, unsigned *count, int cx, int cy, int row)
{
    /* Largest |2*x-cx| with dx² + dy² < (2R)², indexed by |2*y-cy|. */
    static const uint8_t extent[2 * LEVEL_R] = {23, 23, 23, 23, 23, 23, 23, 22, 22, 22, 21, 21, 20, 20, 19, 18, 17, 16, 15, 14, 13, 11, 9, 6};
    int dy = 2 * row - cy;
    if (dy < 0) dy = -dy;
    if (dy >= 2 * LEVEL_R) return;
    /* Both circle centres stay at least 53 half-pixels from the left edge. */
    edges[(*count)++] = (cx - extent[dy] + 1) / 2;
    edges[(*count)++] = (cx + extent[dy]) / 2 + 1;
}

static unsigned row_edges(int row, int edges[6])
{
    unsigned n = 0;
    if (s_mode == 2U) {
        if (s_white_bg) { edges[n++] = 0; edges[n++] = LEVEL_W; }
        circle_edges(edges, &n, LEVEL_W - 1 - s_dx, LEVEL_H - 1 - s_dy, row);
        circle_edges(edges, &n, LEVEL_W - 1 + s_dx, LEVEL_H - 1 + s_dy, row);
    } else if (s_horizon) {
        int32_t left = s_offset + s_ny * (2 * row - LEVEL_H + 1) - s_nx * (LEVEL_W - 1);
        int32_t right = left + 2 * s_nx * (LEVEL_W - 1);
        if (left >= 0 || right >= 0) {
            edges[n++] = left >= 0 ? 0 : (-left + 2 * s_nx - 1) / (2 * s_nx);
            edges[n++] = right >= 0 ? LEVEL_W : left / (-2 * s_nx) + 1;
        }
        if (row == LEVEL_H / 2) {
            edges[n++] = 4; edges[n++] = 13;
            edges[n++] = LEVEL_W - 13; edges[n++] = LEVEL_W - 4;
        }
    }
    /* Sorted edge pairs are precisely the white runs, including XOR overlaps. */
    for (unsigned i = 1; i < n; ++i) {
        int edge = edges[i];
        unsigned j = i;
        while (j && edges[j - 1] > edge) { edges[j] = edges[j - 1]; --j; }
        edges[j] = edge;
    }
    return n;
}

static void draw_graph(lv_event_t *event)
{
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t box, clip;
    lv_obj_get_coords(s_graph, &box);
    clip = layer->_clip_area;
    clip.x1 = LV_MAX(clip.x1, box.x1);
    clip.x2 = LV_MIN(clip.x2, box.x2);
    clip.y1 = LV_MAX(clip.y1, box.y1);
    clip.y2 = LV_MIN(clip.y2, box.y2);
    if (clip.x1 > clip.x2 || clip.y1 > clip.y2) return;
    lv_draw_fill_dsc_t fill;
    lv_draw_fill_dsc_init(&fill);
    fill.color = lv_color_white();
    for (int y = clip.y1; y <= clip.y2; ++y) {
        int edges[6];
        unsigned count = row_edges(y - box.y1, edges);
        for (unsigned i = 0; i < count; i += 2) {
            lv_area_t span = { LV_MAX(clip.x1, box.x1 + edges[i]), y,
                               LV_MIN(clip.x2, box.x1 + edges[i + 1] - 1), y };
            if (span.x1 <= span.x2) lv_draw_fill(layer, &fill, &span);
        }
    }
}

/* 格式固定：X-1.00g / Y 0.00g / Z 0.00g；统一小数点列。 */
static void print_g(uint8_t n, char axis, float g)
{
    char *t = s_text[n];
    uint16_t num;
    if (g > 9.99f) g = 9.99f;
    if (g < -9.99f) g = -9.99f;
    t[0] = axis;
    num = (uint16_t)(fabsf(g) * 100.0f + 0.5f);
    t[1] = (g < 0.0f && num != 0U) ? '-' : ' ';
    t[2] = (char)('0' + num / 100U);
    t[3] = '.';
    t[4] = (char)('0' + (num / 10U) % 10U);
    t[5] = (char)('0' + num % 10U);
    t[6] = 'g'; t[7] = '\0';
    lv_obj_invalidate(s_label[n]);
}
static void print_angle(float angle)
{
    uint16_t n;
    char *t = s_text[3];
    if (angle < 0.0f) angle = -angle;
    if (angle > 99.99f) angle = 99.99f;
    n = (uint16_t)(angle * 100.0f + 0.5f);
    t[0] = ' '; t[1] = n >= 1000U ? (char)('0' + n / 1000U) : ' ';
    t[2] = (char)('0' + n / 100U % 10U);
    t[3] = '.';
    t[4] = (char)('0' + (n / 10U) % 10U);
    t[5] = (char)('0' + n % 10U);
    t[6] = '\0';
    lv_obj_invalidate(s_label[3]);
}

static void level_tick(lv_timer_t *timer)
{
    float x, y, z, angle, h, plumb_deg;
    uint32_t seq;
    (void)timer;
    if (!SC7A20_AlgoLevelerGet(&x, &y, &z, &seq)) return;
    if (s_filter_samples && seq == s_sample_seq) return;
    s_sample_seq = seq;
    if (!s_filter_samples) {
        s_ax = x; s_ay = y; s_az = z; s_filter_samples = 1U;
    } else {
        /* Warm up on the samples already received, then use the steady 1/5 EMA. */
        if (s_filter_samples < 5U) ++s_filter_samples;
        float gain = 1.0f / s_filter_samples;
        s_ax += gain * (x - s_ax);
        s_ay += gain * (y - s_ay);
        s_az += gain * (z - s_az);
    }
    x = s_ax * 0.001f; y = s_ay * 0.001f; z = s_az * 0.001f;

    /* 45°中心、总宽4°回差：水平→铅锤47°，铅锤→水平43°。
     * plumb_deg 是与Z轴夹角，所以两种转换条件方向相反：
     * 水平模式在夹角降到43°进入铅锤，铅锤模式升到47°退出。 */
    h = sqrtf(x * x + y * y);
    plumb_deg = atan2f(h, fabsf(z)) * s_to_deg;
    if (s_mode == 2U) {
        if (plumb_deg >= LEVEL_PLUMB_EXIT)
            s_mode = fabsf(y) > fabsf(x) ? 1U : 0U;
    } else if (plumb_deg <= LEVEL_PLUMB_ENTER) {
        s_mode = 2U;
    } else {
        s_mode = fabsf(y) > fabsf(x) ? 1U : 0U;
    }
    if (s_mode == 2U) {
        angle = plumb_deg;
    } else {
        /* 水平偏差沿最近的X/Y轴取值，不产生双倍角。 */
        angle = (s_mode == 0U ? atan2f(fabsf(y), fabsf(x)) :
                 atan2f(fabsf(x), fabsf(y))) * s_to_deg;
    }
    render_graphics(x, y, z, h, plumb_deg);
    print_g(0U, 'X', x); print_g(1U, 'Y', y); print_g(2U, 'Z', z);
    print_angle(angle);
    /* 角度符号始终白色，不随平衡状态变色。 */
}

/* 水平仪在运行期间持续采样、禁止进入DeepSleep；
 * 进入/退出仍通过sensor_task切换50Hz/25Hz ODR，UI不直接执行I2C。 */
static void level_create(void)
{
    uint8_t i;
    if (s_screen) return;
    s_filter_samples = 0U; s_sample_seq = 0U;
    s_mode = 0U;
    /* 重入不沿用上一次的临时数值，等待sensor_task刷新三轴镜像。 */
    memcpy(s_text[0], "X 0.00g", 8);
    memcpy(s_text[1], "Y 0.00g", 8);
    memcpy(s_text[2], "Z 0.00g", 8);
    memcpy(s_text[3], "  0.00", 7);
    pm_api_set_sleep_block(PM_BLOCK_LEVELER, 1U);
    pm_api_refresh_idle();
    SC7A20_AlgoLevelerSet(1U);
    ui_orientation_lock_set(1U);
    s_screen = lv_obj_create(NULL);
    lv_obj_set_size(s_screen, 160, 40);
    lv_obj_set_style_bg_color(s_screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_screen, 0, 0);
    lv_obj_set_style_pad_all(s_screen, 0, 0);
    lv_obj_remove_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(s_screen, LV_SCROLLBAR_MODE_OFF);

    s_graph = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_graph);
    lv_obj_remove_flag(s_graph, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_graph, LEVEL_W, LEVEL_H);
    lv_obj_set_pos(s_graph, 0, 0);
    lv_obj_add_event_cb(s_graph, draw_graph, LV_EVENT_DRAW_MAIN, NULL);

    /* 102px图形 + 2px黑色间隔 + 7字符×8px=56px数值，刚好160px。 */
    for (i = 0U; i < 4U; ++i) {
        s_label[i] = lv_label_create(s_screen);
        lv_obj_set_pos(s_label[i], LEVEL_W + LEVEL_GAP, 1 + 10 * i);
        lv_obj_set_size(s_label[i], 160 - LEVEL_W - LEVEL_GAP, 9);
        lv_obj_set_style_pad_all(s_label[i], 0, 0);
        lv_obj_set_style_bg_opa(s_label[i], LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(s_label[i], lv_color_black(), 0);
        lv_obj_set_style_text_color(s_label[i], lv_color_white(), 0);
        lv_obj_set_style_text_font(s_label[i], &lv_font_unscii_8, 0);
        lv_label_set_long_mode(s_label[i], LV_LABEL_LONG_MODE_CLIP);
        lv_label_set_text_static(s_label[i], s_text[i]);
    }
    /* UNSCII-8仅覆盖ASCII，角度符号单独使用4px白色细圆环。 */
    s_degree = lv_obj_create(s_screen);
    lv_obj_set_size(s_degree, 4, 4);
    lv_obj_set_pos(s_degree, LEVEL_W + LEVEL_GAP + 49, 31);
    lv_obj_set_style_radius(s_degree, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_degree, 1, 0);
    lv_obj_set_style_border_color(s_degree, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(s_degree, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(s_degree, 0, 0);

    s_timer = lv_timer_create(level_tick, LEVEL_PERIOD_MS, NULL);
    render_graphics(-1.0f, 0.0f, 0.0f, 1.0f, 0.0f);
}
static void level_activate(void)
{
    if (!s_screen) return;
    level_tick(NULL);
    lv_screen_load(s_screen);
    lv_obj_invalidate(s_screen);
}
static void level_run(app_action_t action)
{
    /* MENU、NEXT、CONF以及三键双击/长按均只执行退出，不再归零。 */
    if (action != APP_ACTION_NONE) menu_app_exit();
}
static void level_destroy(void)
{
    SC7A20_AlgoLevelerSet(0U);
    pm_api_set_sleep_block(PM_BLOCK_LEVELER, 0U);
    if (s_timer) { lv_timer_delete(s_timer); s_timer = NULL; }
    if (s_screen) { lv_obj_delete(s_screen); s_screen = NULL; }
    s_graph = s_degree = NULL;
    for (uint8_t i = 0U; i < 4U; ++i) s_label[i] = NULL;
    ui_orientation_lock_set(0U);
}
const menu_app_t menu_app_leveler = {
    .label = "Leveler",
    .create = level_create, .activate = level_activate,
    .run = level_run, .destroy = level_destroy
};
