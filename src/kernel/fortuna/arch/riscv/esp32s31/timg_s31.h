#ifndef FORTUNA_S31_TIMG_H
#define FORTUNA_S31_TIMG_H

#include "types.h"

/*
 * TIMG0 的 T0 定时器，当前只当计数器用。
 *
 * 寄存器布局来自 ESP-IDF master 的
 * components/soc/esp32s31/register/soc/timer_group_reg.h，
 * 基址 0x20580000 与 reg_base.h 的 DR_REG_TIMERG0_BASE 一致。
 * 这里只用 CONFIG0 / LO / HI / UPDATE / LOAD*，一个中断位都不碰。
 */

/* 装分频、清零计数器并启动。divider 直接写进字段，不在这里减一。 */
void s31_timg_t0_start(u32 divider);

/* 读 64 位计数（先写 UPDATE 锁存，再读 LO/HI，避免读到撕裂值）。 */
u64 s31_timg_t0_count(void);

/* 停表。 */
void s31_timg_t0_stop(void);

/*
 * 武装 T0 的周期中断：分频 -> 比较值 -> 开 TIMG 侧中断 -> 写中断矩阵
 * 映射到 cpu_int -> 在 CLIC 里置 IE（这颗核的 mie 不可写，见 .c 注释）。
 *
 * divider 是分频字段原值（源时钟 40 MHz XTAL，实测 field=80 得 500 kHz，
 * 即字段就是除数，不减一）；alarm 是计数值，不是微秒。
 * cpu_int 必须是外部号段 16..47（0..15 被核内部占用），矩阵里存的就是它。
 */
void s31_timg_t0_irq_start(u32 divider, u32 alarm, u32 cpu_int);

/* 中断里累加的计数，供主循环对账。 */
u32 s31_timg_irq_count(void);

/*
 * 中断侧的时间戳统计（trap_m.S 直接维护）：
 * 差值 = 相邻两次进入中断之间的 mcycle 数，反映"中断到中断"的真实间隔。
 * 主循环读走之后自己写回初值（min=0xffffffff, max=0）重新开一个窗口。
 */
extern volatile u32 s31_irq_prev;
extern volatile u32 s31_irq_dt_min;
extern volatile u32 s31_irq_dt_max;

/* 取证用：TIMG0 的 INT_ST 原值（bit0 = T0）。 */
u32 s31_timg_int_st(void);

/* 取证用：CSR 回读。 */
u32 s31_csr_mie(void);
u32 s31_csr_mstatus(void);

/* 取证用：CLIC 内存映射寄存器原值（CFG/INFO/门限/某一路控制字）。 */
u32 s31_clic_cfg(void);
u32 s31_clic_info(void);
u32 s31_clic_thresh(void);
u32 s31_clic_int_ctrl(u32 n);

/* 临时关/开某一路 CLIC 中断（帧内时序保护用），见 .c 里的注意事项。 */
void s31_clic_irq_mask(u32 n);
void s31_clic_irq_unmask(u32 n);

#endif
