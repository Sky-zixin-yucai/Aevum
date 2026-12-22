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
 * CPU 频率是 80 MHz（实测，不是标称）：上板让心跳同时打 tick 与
 * rdcycle 换算的毫秒，100 拍对应的芯片时间恒为 1000 ms，而墙上时间是
 * 4.0 秒 —— 比例正好 4.0，说明计数率是 80 MHz。
 *
 * 早先记的"320 MHz"是循环论证的产物：用假设的 320 MHz 把 rdcycle 差值
 * 换算成 10 ms，再拿这个 10 ms 去验证频率，两边自洽但都不碰真时钟。
 * 板子标称 320 MHz 指的是 PLL 跑满时的主频；我们没配 PLL，bootloader
 * 交过来时就是 80 MHz XTAL。要把主频抬到 320 MHz 得先拿到 Reset and
 * Clock 章的寄存器定义（TRM 未发布），届时只改这个常量即可。
 *
 * 32 位周期数在 80 MHz 下每 53.7 秒回绕一次，32 位微秒计数同样在
 * 53.7 秒回绕（除数就是 80）。短间隔比较用 s31_elapsed_us()，它自己
 * 处理回绕；需要跨过 53.7 秒的时间轴（周期排点、长时间统计）一律用
 * 64 位周期数 s31_cycles64()。
 */

#define S31_CPU_HZ 80000000u
#define S31_US_PER_S 1000000u

void s31_time_init(void);

/* 原始周期数，32 位，回绕约 53.7 秒 */
u32 s31_cycles32(void);

/* 微秒，32 位，回绕约 53.7 秒 */
u32 s31_now_us(void);

/* 毫秒，取自 64 位周期数，回绕约 49 天；跨长时间轴用它 */
u32 s31_now_ms(void);

/* 64 位周期数，写 TIMG 比较值时用；不做除法，避免拉进 64 位软除 */
u64 s31_cycles64(void);

/* 自 since 起经过的微秒数，自带回绕处理 */
u32 s31_elapsed_us(u32 since);

/* 忙等 ms 毫秒，供 bring-up 阶段使用 */
void s31_busy_wait_us(u32 us);

#endif
