/*
 * ESP32-S31 的 M 模式入口。
 *
 * 为什么是 M 模式：上板实测（见 .excluded/s31-bringup/NOTES.md 第 7 节）
 * `mret` 把 PC 送到 S 模式入口后，第一条指令就报非法指令
 * （mcause=2、mepc=0x2F00005C = s_entry）。所以这颗芯片没有可用的 S 模式，
 * 也就没有 Sv32 分页和用户态。内核在这块板上以一个特权级运行。
 *
 * 与 arch/riscv/start.S 的区别只有三处：多了 mtvec/PMP/委托表，
 * 少了 sret 前后那一套；bss 清零和 `call main` 保持一致。
 */

    .section .text.boot, "ax", @progbits
    .globl _start

_start:
    la   sp, stack_top

    /* trap 入口先装上：后面任何一条非法指令都要能开口说话，不能静默。
       mtvec 指向 64 字节对齐的向量表（CLIC 语义，见 trap_m.S 顶部说明），
       不是处理函数本体的地址。 */
    la   t0, m_trap_table
    csrw mtvec, t0

    /* 保存区地址交给 mscratch，trap 里靠它换出寄存器而不破坏 sp */
    la   t0, m_trap_area
    csrw mscratch, t0

    /* PMP 全开（NAPOT）。M 模式自己不受 PMP 约束，但外设与 SRAM 必须先放行，
       以后要给某个地址段上锁时，从这里改。 */
    li   t0, -1
    csrw pmpaddr0, t0
    li   t0, 0x1f
    csrw pmpcfg0, t0

    /* 没有下级特权级，委托表全部清零：任何异常都回 M 模式，由我们自己处理 */
    csrw medeleg, zero
    csrw mideleg, zero

    /* 第一版不打开中断：TIMG 与中断矩阵的寄存器都还没有公开定义。
       时基先靠 rdcycle 轮询推进，见 arch/riscv/esp32s31/time_s31.c */
    csrw mie, zero

    la   t0, __bss_start
    la   t1, __bss_end
1:
    bgeu t0, t1, 2f
    sw   zero, 0(t0)
    addi t0, t0, 4
    j    1b

2:
    call main

3:
    wfi
    j    3b
