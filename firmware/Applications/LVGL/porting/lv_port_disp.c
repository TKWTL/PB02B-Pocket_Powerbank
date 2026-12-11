/**
 * @file lv_port_disp_template.c
 *
 */

/*Copy this file as "lv_port_disp.c" and set this value to "1" to enable content*/
#if 1

/*********************
 *      INCLUDES
 *********************/
#include "lv_port_disp.h"
#include <stdbool.h>
#include <string.h>

#include "applications.h"

/*********************
 *      DEFINES
 *********************/
#define MY_DISP_HOR_RES    160
#define MY_DISP_VER_RES    40
 
#ifndef MY_DISP_HOR_RES
    #warning Please define or replace the macro MY_DISP_HOR_RES with the actual screen width, default value 320 is used for now.
    #define MY_DISP_HOR_RES    320
#endif

#ifndef MY_DISP_VER_RES
    #warning Please define or replace the macro MY_DISP_VER_RES with the actual screen height, default value 240 is used for now.
    #define MY_DISP_VER_RES    240
#endif

#define BYTE_PER_PIXEL (LV_COLOR_FORMAT_GET_SIZE(LV_COLOR_FORMAT_RGB565_SWAPPED)) /*will be 2 for RGB565 */

/* 写屏时比窗口多送的 2 个像素（4 字节）：位于窗口右下角之外，不承载图像内容，
 * 由 disp_fill_ramwr_tail() 固定填 0x10，不发送缓冲区残留的随机值。 */
#define GC9D01_RAMWR_TAIL_BYTES     4U
#define GC9D01_RAMWR_TAIL_FILL      0x10U

/**********************
 *      TYPEDEFS
 **********************/

/**********************
 *  STATIC PROTOTYPES
 **********************/
static void disp_init(void);

static void disp_flush(lv_display_t * disp, const lv_area_t * area, uint8_t * px_map);

/**********************
 *  STATIC VARIABLES
 **********************/
/* LVGL 渲染缓冲：160×16×2 = 5120B，尾部另预留 4B RAMWR 补偿像素。
 * 2026-10 UI 启动卡死：原 uint8_t fb[] 未显式保证 4B 对齐；LVGL 的
 * lv_display_set_buffers() 对 buf1 对齐检查失败时进入默认 while(1)
 * 断言处理器，UI 卡在初始化阶段（UID3 h=0/p=24），其他任务仍运行。
 * 将 aligned 属性加到 fb 声明后，实机 UI 心跳与刷新恢复正常。
 * 注意：属性必须作用于数组声明，放在函数调用前不生效。 */
static uint8_t fb[MY_DISP_HOR_RES * 16 * 2 + GC9D01_RAMWR_TAIL_BYTES]
    __attribute__((aligned(LV_DRAW_BUF_ALIGN)));

/**********************
 *      MACROS
 **********************/

/**********************
 *   GLOBAL FUNCTIONS
 **********************/

/* Render complete pixel pairs at partial-window boundaries. LVGL also calls
 * this event when choosing how many rows fit in a draw-buffer tile. Both
 * dimensions of this panel are even, so rounding stays inside the screen. */
static void disp_round_area(lv_event_t *event)
{
    lv_area_t *area = lv_event_get_param(event);
    area->x1 &= ~1;
    area->y1 &= ~1;
    area->x2 |= 1;
    area->y2 |= 1;
}

void lv_port_disp_init(void)
{
    /*-------------------------
     * Initialize your display
     * -----------------------*/
    disp_init();

    /*------------------------------------
     * Create a display and set a flush_cb
     * -----------------------------------*/
    lv_display_t * disp = lv_display_create(MY_DISP_HOR_RES, MY_DISP_VER_RES);
    lv_display_set_flush_cb(disp, disp_flush);
    lv_display_add_event_cb(disp, disp_round_area, LV_EVENT_INVALIDATE_AREA, NULL);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565_SWAPPED);
    
    /* Full-screen single buffer（fb 在文件作用域定义；此处只把 5120B 交给 LVGL，
       尾部 4B 余量不纳入缓冲区尺寸，留给 RAMWR 多送的 2 像素） */
    lv_display_set_buffers(disp,
                           fb,                // buf1: full screen
                           NULL,              // buf2: none (single buffer)
                           MY_DISP_HOR_RES * 16 * 2,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
}

/**********************
 *   STATIC FUNCTIONS
 **********************/

/* 填充 RAMWR 多送 2 像素用的 4 字节尾部填充值。
 * 缓冲区尾部余量正好只有这 4B，若 px_map 不是缓冲区首地址，调用方需自行保证尾部有余量。 */
static void disp_fill_ramwr_tail(uint8_t * px_map, uint32_t px_cnt)
{
    uint8_t * tail = px_map + px_cnt;
    uint32_t i;

    for (i = 0; i < GC9D01_RAMWR_TAIL_BYTES; i++) {
        tail[i] = (uint8_t)GC9D01_RAMWR_TAIL_FILL;
    }
}

/*Initialize your display and the required peripherals.*/
static void disp_init(void)
{
    GC9D01_Init();
    //GC9D01_rotation(1);
}

volatile bool disp_flush_enabled = true;

/* Enable updating the screen (the flushing process) when disp_flush() is called by LVGL
 */
void disp_enable_update(void)
{
    disp_flush_enabled = true;
}

/* Disable updating the screen (the flushing process) when disp_flush() is called by LVGL
 */
void disp_disable_update(void)
{
    disp_flush_enabled = false;
}

/*Flush the content of the internal buffer the specific area on the display.
 *`px_map` contains the rendered image as raw pixel map and it should be copied to `area` on the display.
 *You can use DMA or any hardware acceleration to do this operation in the background but
 *'lv_display_flush_ready()' has to be called when it's finished.*/
static void disp_flush(lv_display_t * disp_drv, const lv_area_t * area, uint8_t * px_map)
{
    if(!disp_flush_enabled) {
        lv_display_flush_ready(disp_drv);
        return;
    }

    uint32_t w = (uint32_t)(area->x2 - area->x1 + 1);
    uint32_t h = (uint32_t)(area->y2 - area->y1 + 1);

    uint32_t bytes = w * h * BYTE_PER_PIXEL;
    /* Keep the module's last-two-pixel workaround at the right screen edge.
     * Interior windows must only receive the pixels rendered for that tile. */
    if (area->x2 == MY_DISP_HOR_RES - 1) {
        disp_fill_ramwr_tail(px_map, bytes);
        bytes += GC9D01_RAMWR_TAIL_BYTES;
    }
    GC9D01_SetWindow((uint16_t)area->x1, (uint16_t)area->y1, (uint16_t)area->x2, (uint16_t)area->y2);
    GC9D01_RamWrite(px_map, bytes);

    lv_display_flush_ready(disp_drv);
}

#else /*Enable this file at the top*/

/*This dummy typedef exists purely to silence -Wpedantic.*/
typedef int keep_pedantic_happy;
#endif
