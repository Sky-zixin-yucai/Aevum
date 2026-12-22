/*
 * ESP32-S31 M 模式 trap 入口。
 *
 * 关键约束（实测）：这颗核的 mtvec 是 CLIC 语义。写 0x2F00005C 读回来是
 * 0x2F000043 —— 低两位被强制成 3（CLIC 模式），基址被截到 64 字节对齐。
 * 也就是说 mtvec 指向的是一张 4 字节一项的表，trap 时按 cause 索引。
 * 第一版把入口直接放在 0x5C，被截成 0x40，trap 就跳进我们自己的代码中间，
 * 绕一圈回到 _start，表现为"板子从开头重跑、但没有任何复位日志"。
 *
 * 因此这里给出一张 64 项的表，每一项都是跳同一个入口：
 * 硬件无论是"按 cause 索引表"还是"直接跳表首"，都会进同一个处理程序。
 *
 * 处理程序只做一件事：把 mcause 和 mepc 打到串口，然后停机。
 * 目的不是容错，是让故障可读——没有这个，出错就是一片沉默。
 * 打印全部用汇编直写 UART0，不调用 C、不动栈：trap 可能发生在任何时刻，
 * sp 是否可信不做假设；寄存器借用 mscratch 换出，存进 m_trap_area。
 *
 * 每个字符之间必须留延时：这颗板子的 UART 不是 16550，状态寄存器位置未知，
 * 不能等"发送就绪"，只能把字距拉开（与 bringup.S 同法）。
 */

    .section .text, "ax", @progbits

    /*
     * 向量表：64 项 × 4 字节 = 256 字节。
     * 必须禁止压缩指令，否则 c.j 只占 2 字节，表项间距全乱。
     */
    .balign 64
    .globl m_trap_table
m_trap_table:
    .option push
    .option norvc
    .rept 64
    j     m_trap_common
    .endr
    .option pop

    .balign 16
    .globl m_trap_common
m_trap_common:
    csrrw t0, mscratch, t0      /* t0 = 保存区，mscratch = 原 t0 */
    sw    t1, 4(t0)
    sw    t2, 8(t0)

    csrr  s0, mcause
    csrr  s1, mepc
    csrr  s2, mtval

    li    a1, 0x2038A000        /* UART0，THR 在偏移 0 */

    /*
     * 辅助函数一律用显式链接寄存器（s3 = 外层链接，s4 = hex32 内的链接）。
     * 用 call/ret 会互相踩 ra：hex32 内部的 call 会覆盖它自己的返回地址，
     * 结果是打了 8 位数字之后跳回自己内部，卡死——第一版就是这么断的。
     */
    li    a2, 99                /* 'c' */
    jal   s4, putc_asm
    mv    a0, s0
    jal   s3, hex32

    li    a2, 32                /* ' ' */
    jal   s4, putc_asm
    li    a2, 101               /* 'e' */
    jal   s4, putc_asm
    mv    a0, s1
    jal   s3, hex32

    li    a2, 32
    jal   s4, putc_asm
    li    a2, 118               /* 'v' */
    jal   s4, putc_asm
    mv    a0, s2
    jal   s3, hex32

    li    a2, 10                /* '\n' */
    jal   s4, putc_asm

halt:
    j     halt

/* a2 = 字符，a1 = UART0，返回地址 s4；破坏 t6 */
putc_asm:
    sb    a2, 0(a1)
    li    t6, 24000
1:
    addi  t6, t6, -1
    bnez  t6, 1b
    jr    s4

/* a0 = 值，a1 = UART0，a2 = 字符，返回地址 s3；破坏 t3/t4/t5/s4 */
hex32:
    li    t3, 28
1:
    srl   a2, a0, t3
    andi  a2, a2, 0xf
    li    t5, 10
    blt   a2, t5, 2f
    addi  a2, a2, 87            /* 'a' - 10 */
    j     3f
2:
    addi  a2, a2, 48            /* '0' */
3:
    jal   s4, putc_asm
    addi  t3, t3, -4
    bge   t3, zero, 1b
    jr    s3
