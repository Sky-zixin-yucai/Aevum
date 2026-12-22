#include "timg_s31.h"

#include "platform.h"
#include "time_s31.h"

/*
 * TIMG T0 的最小驱动：只跑计数器，不开中断。
 *
 * 先做这一步是因为"分频语义"和"计时时钟是谁"两件事都只能实测确认：
 * IDF 的 divider 字段是否要减一、T0 的源时钟是 APB 还是 XTAL，头文件里
 * 只写了 "prescaler value"，没有写单位。拿 rdcycle（80 MHz，已用墙上
 * 时间标定过）对照 T0 的计数增量，一次上板就能把两件事同时定下来。
 */

#define TIMG0 0x20580000u

#define T0CONFIG (TIMG0 + 0x00u)
#define T0LO (TIMG0 + 0x04u)
#define T0HI (TIMG0 + 0x08u)
#define T0UPDATE (TIMG0 + 0x0cu)
#define T0ALARMLO (TIMG0 + 0x10u)
#define T0ALARMHI (TIMG0 + 0x14u)
#define T0LOADLO (TIMG0 + 0x18u)
#define T0LOADHI (TIMG0 + 0x1cu)
#define T0LOAD (TIMG0 + 0x20u)
#define T0INT_ENA (TIMG0 + 0x70u)
#define T0INT_CLR (TIMG0 + 0x7cu)

/* 中断矩阵里 TIMG0 T0 那一路的映射寄存器（6 位，写 CPU 中断号） */
#define INTR_MAP_TG0_T0 0x20585064u

/*
 * 这颗核的中断控制器是 CLIC，而且寄存器是内存映射的，不靠 mie：
 *   CLIC 基址 0x10800000，每路 4 字节的控制字在 0x10801000 + n*4。
 *   控制字里 IP=bit0（pending）、IE=bit8（使能）、ATTR=bit16..18、CTL=bit31:24（优先级）。
 *   全局门限在 0x10800000+8 的 bit31:24。
 * 上板实测：往 mie 写 1<<8 回读仍是 0，所以 mie 这条路对这颗核无效。
 * 另外 IDF 的 intr_matrix_route 会把 CPU 中断号整体 +16 再写进矩阵
 * （SOC_CPU_INTR_NUM=32、RV_TOTAL_INT_COUNT=48 → 0..15 是内部号段），
 * 所以外部源要用 16 起步的号，之前写 8 落在了内部号段。
 */
#define CLIC_BASE 0x10800000u
#define CLIC_CTRL_BASE (CLIC_BASE + 0x1000u)
#define CLIC_THRESH (CLIC_BASE + 0x08u)
#define CLIC_CFG (CLIC_BASE + 0x00u)
#define CLIC_INFO (CLIC_BASE + 0x04u)

#define CLIC_IE 0x00000100u  /* bit8 */
#define CLIC_CTL_S 24u       /* 优先级字段 */

#define T0_ALARM_EN 0x00000400u   /* bit10 */
#define T0_DIVIDER_S 13u
#define T0_AUTORELOAD 0x20000000u /* bit29 */
#define T0_INCREASE 0x40000000u   /* bit30 */
#define T0_EN 0x80000000u         /* bit31 */

/* trap_m.S 的中断分支直接 +1，符号名必须一致 */
volatile u32 s31_trap_irq_count;

/*
 * 中断侧的时间戳统计，由 trap_m.S 在中断里直接维护：
 * s31_irq_prev 是上一拍进入中断时的 mcycle，差值即"中断到中断"的真实间隔；
 * min/max 由汇编里几条比较更新，不带除法、不出 UART。
 * 和主循环侧算出来的 dt 不是一回事：那边还包含循环体的工作量。
 */
volatile u32 s31_irq_prev;
volatile u32 s31_irq_dt_min;
volatile u32 s31_irq_dt_max;

static u32 timg_read(u32 reg)
{
    return *(volatile u32 *)reg;
}

static void timg_write(u32 reg, u32 value)
{
    *(volatile u32 *)reg = value;
}

void s31_timg_t0_start(u32 divider)
{
    /* 先停再装，避免写到一半被计数打断 */
    timg_write(T0CONFIG, 0);
    timg_write(T0LOADHI, 0);
    timg_write(T0LOADLO, 0);
    timg_write(T0LOAD, 1);

    timg_write(T0CONFIG, (divider << T0_DIVIDER_S) | T0_INCREASE | T0_EN);
}

u64 s31_timg_t0_count(void)
{
    u32 hi;
    u32 lo;
    u32 hi2;

    do {
        timg_write(T0UPDATE, 1);
        hi = timg_read(T0HI);
        lo = timg_read(T0LO);
        hi2 = timg_read(T0HI);
    } while (hi != hi2);

    return ((u64)hi << 32) | lo;
}

void s31_timg_t0_stop(void)
{
    u32 config = timg_read(T0CONFIG);

    timg_write(T0CONFIG, config & ~T0_EN);
}

/*
 * 中断路径。三个"只能上板确认"的点，这里各自做了最保守的选择：
 *
 * 1. 分频字段就是除数（field=80 -> 500.000 kHz，源是 40 MHz XTAL），
 *    所以 1 MHz 用 field=40，10 ms 周期就用 alarm=10000。
 * 2. 中断矩阵每路一个 6 位映射寄存器，默认 0；这里显式写成 cpu_int，
 *    不赌默认值。
 * 3. CPU 侧使能不靠 mie 靠 CLIC（见文件头注释）：mie 写不进去，
 *    实测写 1<<8 回读仍是 0；改走 CLIC 控制字的 IE 位之后中断才进来。
 */
void s31_timg_t0_irq_start(u32 divider, u32 alarm, u32 cpu_int)
{
    u32 word;

    timg_write(T0CONFIG, 0);
    timg_write(T0LOADHI, 0);
    timg_write(T0LOADLO, 0);
    timg_write(T0LOAD, 1);

    timg_write(T0ALARMHI, 0);
    timg_write(T0ALARMLO, alarm);

    timg_write(T0CONFIG,
               (divider << T0_DIVIDER_S) | T0_INCREASE | T0_AUTORELOAD |
                   T0_ALARM_EN | T0_EN);

    timg_write(T0INT_CLR, 1);
    timg_write(T0INT_ENA, 1);

    /* 矩阵里存的就是 CPU 中断号（IDF 侧 = rv_int_num + 16） */
    timg_write(INTR_MAP_TG0_T0, cpu_int & 0x3fu);

    /* CLIC：门限拉到 0，优先级给满，再置 IE */
    timg_write(CLIC_THRESH, 0);
    word = timg_read(CLIC_CTRL_BASE + cpu_int * 4u);
    word &= ~(0xffu << CLIC_CTL_S);
    word |= 0xe0u << CLIC_CTL_S; /* NLBITS=3 → 0xe0 表示最高优先级 7 */

    /* 统计基线要在开中断之前立好，否则第一拍的差值会从开机算起 */
    s31_irq_prev = s31_cycles32();
    s31_irq_dt_min = 0xffffffffu;
    s31_irq_dt_max = 0;

    timg_write(CLIC_CTRL_BASE + cpu_int * 4u, word | CLIC_IE);

    __asm__ volatile("csrs mstatus, %0" ::"r"(0x8u)); /* MIE */
}

u32 s31_clic_cfg(void)
{
    return timg_read(CLIC_CFG);
}

u32 s31_clic_info(void)
{
    return timg_read(CLIC_INFO);
}

u32 s31_clic_thresh(void)
{
    return timg_read(CLIC_THRESH);
}

u32 s31_clic_int_ctrl(u32 n)
{
    return timg_read(CLIC_CTRL_BASE + (n & 0x3fu) * 4u);
}

/*
 * 临时关/开某一路中断。给"帧内不能被打断"的时序用（WS2812 之类）。
 * 这期间若有 alarm 触发，pending 会留在 TIMG 的 INT_ST 里，开回来以后
 * 中断照样进去——但 ALARM_EN 是自清零位，要等中断体重挂，
 * 所以关得越短越好，且不要指望这期间的节拍还准。
 */
void s31_clic_irq_mask(u32 n)
{
    u32 reg = CLIC_CTRL_BASE + (n & 0x3fu) * 4u;

    timg_write(reg, timg_read(reg) & ~CLIC_IE);
}

void s31_clic_irq_unmask(u32 n)
{
    u32 reg = CLIC_CTRL_BASE + (n & 0x3fu) * 4u;

    timg_write(reg, timg_read(reg) | CLIC_IE);
}

u32 s31_timg_irq_count(void)
{
    return s31_trap_irq_count;
}

u32 s31_timg_int_st(void)
{
    return timg_read(TIMG0 + 0x78u);
}

u32 s31_csr_mie(void)
{
    u32 v;

    __asm__ volatile("csrr %0, mie" : "=r"(v));
    return v;
}

u32 s31_csr_mstatus(void)
{
    u32 v;

    __asm__ volatile("csrr %0, mstatus" : "=r"(v));
    return v;
}
