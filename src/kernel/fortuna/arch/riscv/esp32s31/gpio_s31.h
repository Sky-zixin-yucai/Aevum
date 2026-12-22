#ifndef FORTUNA_S31_GPIO_H
#define FORTUNA_S31_GPIO_H

#include "types.h"

/*
 * S31 的引脚输出，只做"把值送到引脚"这一件事。
 *
 * 寄存器依据（ESP-IDF master 的 esp32s31 头，不是按同类芯片类推）：
 * - IO MUX 基址 0x20582000，每引脚 4 字节且偏移 = 4*pin
 *   （核对过 GPIO2/0x8、GPIO20/0x50、GPIO60/0xf0、GPIO62/0xf8）；
 *   MCU_SEL 在 bit14:12，写 1 表示引脚归 GPIO 外设；FUN_IE 在 bit9。
 * - GPIO 基址 0x20583000：OUT_W1TS +0x8、OUT_W1TC +0xc、
 *   ENABLE_W1TS +0x38、IN +0x64；引脚 32..63 走 bank1：
 *   OUT1_W1TS +0x14、OUT1_W1TC +0x18、ENABLE1_W1TS +0x44、IN1 +0x68。
 *
 * 这里不碰 GPIO Matrix 的 OUT_SEL：纯软件控制的引脚只要 MCU_SEL=1 就够，
 * 只有把外设信号（PWM/UART 之类）路由到引脚时才需要写矩阵。
 */

/* 板载 WS2812 的数据线（板上丝印与原理图都是 GPIO60） */
#define S31_WS2812_PIN 60u

/* 配成 GPIO 输出，同时打开输入使能，让 s31_gpio_get 能回读引脚真实电平 */
void s31_gpio_out_init(u32 pin);

void s31_gpio_set(u32 pin, int level);

/* 回读引脚电平（0/1）；未开 FUN_IE 时读数无意义 */
u32 s31_gpio_get(u32 pin);

/*
 * 推一帧 WS2812：每个元素是 0x00GGRRBB（GRB 顺序，灯珠自己按这个排）。
 * 位时序按 80 MHz 折成周期数：周期 100 周期 = 1.25 us，
 *   "0" 是高 28 周期 + 低 72 周期，"1" 是高 56 周期 + 低 44 周期。
 * 帧内不能被打断，所以发送期间关掉 TIMG 那一路中断，发完再开。
 */
void s31_ws2812_send(u32 pin, const u32 *grb, u32 count);

#endif
