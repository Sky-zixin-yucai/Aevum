#ifndef FORTUNA_TIME_S31_H
#define FORTUNA_TIME_S31_H

#include "types.h"

/*
 * S31 的时基，暂时全部靠 rdcycle 轮询。
 *
 * 为什么不直接上 TIMG：TIMG 与中断矩阵的寄存器在 TRM 里都没有发布定义
 * （见 platform_esp32s31.h 的欠账清单）。先把"能测时间"和"能测周期"
 * 这件事解决，中断源留到 TIMG 摸清之后接上，接口不再变。
 *
 * 32 位微秒计数在 320 MHz 下约 71 分钟回绕；比较一律用
 * s31_elapsed_us()，它自己处理回绕，不要直接比大小。
 */

#define S31_CPU_HZ 320000000u
#define S31_US_PER_S 1000000u

void s31_time_init(void);

/* 原始周期数，32 位，回绕约 13.4 秒 */
u32 s31_cycles32(void);

/* 微秒，32 位，回绕约 71 分钟 */
u32 s31_now_us(void);

/* 64 位周期数，写 TIMG 比较值时用；不做除法，避免拉进 64 位软除 */
u64 s31_cycles64(void);

/* 自 since 起经过的微秒数，自带回绕处理 */
u32 s31_elapsed_us(u32 since);

/* 忙等 ms 毫秒，供 bring-up 阶段使用 */
void s31_busy_wait_us(u32 us);

#endif
