#ifndef AEVUM_DRIVERS_VIDEO_VBE_H
#define AEVUM_DRIVERS_VIDEO_VBE_H

#include "kernel/types.h"

/*
 * VBE 1280x800x32 文本栅格器。
 *
 * 屏幕仍是 80x25 个字符格，每格 16x32 像素（8x16 ROM 字模双倍放大），
 * 1280x800 正好铺满。上游只认 vga_text/vga_cell，不感知模式：
 * vga_flush() 把同一份 80x25 影子显存交给这里逐格栅格化。
 *
 * 渲染按格脏检测：只有字符或属性变化的格子重画，静止画面几乎零写入。
 */
int  vbe_init(void);          /* 0 = 已切到图形模式；非 0 = 保持 VGA 文本模式 */
int  vbe_active(void);
void vbe_present(const u16 *cells);   /* cells = 80x25 个 (attr<<8 | ch) */

u32  vbe_width(void);
u32  vbe_height(void);
u32  vbe_last_drawn(void);    /* 上一帧重画的格数，给面板/串口自证用 */

/*
 * 自证用一次实测：把整屏（4MB）顺序填一遍，返回 MB/s，同时给出整屏
 * 重画（2000 格）的格/秒。用来判断显存通路的实际代价，不靠感觉。
 */
void vbe_bench(void);
u32  vbe_fill_mb_s(void);
u32  vbe_full_cells_s(void);

#endif
