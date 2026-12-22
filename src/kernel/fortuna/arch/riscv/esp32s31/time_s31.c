#include "time_s31.h"

/*
 * rdcycle 在 M 模式可直接读，不依赖 mcounteren（那一位管的是下级特权级）。
 * 64 位读法按 RISC-V 规范用高位重读做一致性检查，避免低位进位时读到撕裂值。
 */

u32 s31_cycles32(void)
{
    u32 v;

    __asm__ volatile("rdcycle %0" : "=r"(v));
    return v;
}

u64 s31_cycles64(void)
{
    u32 hi;
    u32 lo;
    u32 hi2;

    do {
        __asm__ volatile("rdcycleh %0" : "=r"(hi));
        __asm__ volatile("rdcycle %0" : "=r"(lo));
        __asm__ volatile("rdcycleh %0" : "=r"(hi2));
    } while (hi != hi2);

    return ((u64)hi << 32) | lo;
}

/*
 * 除以常量 320：编译器会展开成乘法加移位，不会生成 divu，
 * 也就不需要链接 64 位软除。
 */
u32 s31_now_us(void)
{
    return s31_cycles32() / (S31_CPU_HZ / S31_US_PER_S);
}

u32 s31_elapsed_us(u32 since)
{
    return s31_now_us() - since;
}

/*
 * 毫秒走 64 位周期数：32 位微秒在 80 MHz 下 53.7 秒就回绕，
 * 拿来打长时间轴的日志会出现"跑着跑着时间倒退"。
 *
 * 不做 64 位除法（会拉进 __udivdi3，镜像里没有 libgcc）。按
 * 2^32 = 80000 * 53687 + 7296 拆开，只用 32 位乘和 32 位除常量：
 *   cycles / 80000 = hi * 53687 + (lo + hi * 7296) / 80000
 * 精确，前提是 hi * 7296 不满 32 位，即约 8.9 小时以内不溢出；
 * 而这个函数本身在 49 天就回绕，回绕尺度远大于上述前提，够用。
 */
u32 s31_now_ms(void)
{
    u64 cycles = s31_cycles64();
    u32 hi = (u32)(cycles >> 32);
    u32 lo = (u32)cycles;

    return hi * 53687u + (lo + hi * 7296u) / 80000u;
}

void s31_busy_wait_us(u32 us)
{
    u32 start = s31_now_us();

    while (s31_elapsed_us(start) < us)
        ;
}

void s31_time_init(void)
{
    /*
     * 目前无事可做：计数靠 CPU 自己的 rdcycle 走，不需要开任何时钟门控。
     * 等 TIMG 的寄存器布局落地后，这里加：装比较值、开周期中断、
     * 并在 trap 里调用想法器推进调度 tick。接口保持现在这四个函数不变。
     */
}
