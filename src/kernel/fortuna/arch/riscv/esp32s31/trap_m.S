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
 * 处理程序分两条路：
 *
 * 1. 中断（先把 TIMG0 T0 的 INT_ST 判一下）：存下全部通用寄存器 -> 打一行
 *    "i<cause> <mepc>" -> 清 TIMG 中断 -> 原样恢复 -> mret。必须能返回，
 *    否则控制环永远起不来。
 * 2. 异常：打 "c<cause> e<mepc> v<mtval>" 然后停机。目的不是容错，是让
 *    故障可读——没有这个，出错就是一片沉默。
 *
 * t0 不进保存区：进来自动 `csrrw t0, mscratch, t0`（t0=保存区，
 * mscratch=原 t0），出去再交换一次就各自归位，省一个槽位也不会有中间态。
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

    sw    ra, 4(t0)
    sw    t1, 8(t0)
    sw    t2, 12(t0)
    sw    t3, 16(t0)
    sw    t4, 20(t0)
    sw    t5, 24(t0)
    sw    t6, 28(t0)
    sw    a0, 32(t0)
    sw    a1, 36(t0)
    sw    a2, 40(t0)
    sw    a3, 44(t0)
    sw    a4, 48(t0)
    sw    a5, 52(t0)
    sw    a6, 56(t0)
    sw    a7, 60(t0)
    sw    s0, 64(t0)
    sw    s1, 68(t0)
    sw    s2, 72(t0)
    sw    s3, 76(t0)
    sw    s4, 80(t0)
    sw    s5, 84(t0)
    sw    s6, 88(t0)
    sw    s7, 92(t0)
    sw    s8, 96(t0)
    sw    s9, 100(t0)
    sw    s10, 104(t0)
    sw    s11, 108(t0)

    csrr  s0, mcause
    csrr  s1, mepc
    csrr  s2, mtval

    /*
     * 先按"是谁在叫"分流，而不是只看 mcause 的符号位：这颗核的 mcause
     * 高字节带私有状态位（异常实测 0x38000002），符号位不可信。
     * 目前只武装了 TIMG0 T0 一路中断，所以看它的 INT_ST 就够判定。
     */
    li    a3, 0x20580078        /* TIMG0 INT_ST_TIMERS */
    lw    a4, 0(a3)
    andi  a4, a4, 1
    beqz  a4, m_trap_exception

/* ---------------- 中断：清中断 -> 重挂 -> 计数 -> 返回 ---------------- */

    /*
     * 中断侧时间戳：这里读的 mcycle 是"中断刚进来"的时刻（相对入口只差
     * 十几条存寄存器的指令），和主循环侧算出来的 dt 不是一回事。
     * 间隔 = now - prev，80 MHz 下 10 ms 是 800000 周期，远小于 2^32，
     * 所以 32 位无符号减法在 53.7 秒回绕处也不会出错。
     */
    csrr  a5, mcycle

    la    a4, s31_irq_prev
    lw    t1, 0(a4)
    sw    a5, 0(a4)
    sub   a3, a5, t1

    la    a4, s31_irq_dt_min      /* if (dt < min) min = dt */
    lw    t1, 0(a4)
    bgeu  t1, a3, 1f
    j     2f
1:
    sw    a3, 0(a4)
2:
    la    a4, s31_irq_dt_max      /* if (dt > max) max = dt */
    lw    t1, 0(a4)
    bleu  t1, a3, 3f
    j     4f
3:
    sw    a3, 0(a4)
4:

    li    a3, 0x2058007c        /* TIMG0 INT_CLR_TIMERS */
    li    a4, 1
    sw    a4, 0(a3)

    /*
     * ALARM_EN 的权限是 R/W/SC（timer_group_reg.h 原文），也就是触发一次
     * 硬件自己就把它清掉。不清它，这个 alarm 只会响一次——上板实测就是
     * "第一次进了，之后 irq 永远停在 1"。所以每次中断都要重新挂上。
     */
    li    a3, 0x20580000        /* TIMG0 T0CONFIG */
    lw    a4, 0(a3)
    li    a5, 0x00000400        /* ALARM_EN */
    or    a4, a4, a5
    sw    a4, 0(a3)

    /* 计数交给 C 侧读，便于心跳里对账 */
    la    a3, s31_trap_irq_count
    lw    a4, 0(a3)
    addi  a4, a4, 1
    sw    a4, 0(a3)

    /*
     * 控制环在中断里推进：这就是"S31 上硬实时优先"的具体做法。
     * 主循环里跑的是行为核（一步 40 ms）与串口打印（一行 ~9 ms），
     * 两者都不许挡住节拍，所以动作层与关节换算放这儿，进中断就做，
     * 做完立刻回去——实测 852..1265 周期（约 16 us），对 10 ms 无感。
     * 这里不许打印、不许等串口、不许关中断。
     */
    call  s31_irq_control

    /*
     * 恢复前把基址重新立一遍。
     *
     * 上面可能会 `call` C（控制环），编译器可以随手用 t0，所以进到这里时
     * t0 已不一定是保存区。地址是链接期定死的（.trap_area），一条 la 就够，
     * 比把 mscratch 当临时寄存器、或者借 ra 抄原 t0 都稳——那两种写法都
     * 踩过：t1 版让返回后的 t1 变成保存区地址，ra 版让 mepc 变成 0x2f041ea2
     * 直接非法指令。
     */
    la    t0, m_trap_area

    lw    ra, 4(t0)
    lw    t1, 8(t0)
    lw    t2, 12(t0)
    lw    t3, 16(t0)
    lw    t4, 20(t0)
    lw    t5, 24(t0)
    lw    t6, 28(t0)
    lw    a0, 32(t0)
    lw    a1, 36(t0)
    lw    a2, 40(t0)
    lw    a3, 44(t0)
    lw    a4, 48(t0)
    lw    a5, 52(t0)
    lw    a6, 56(t0)
    lw    a7, 60(t0)
    lw    s0, 64(t0)
    lw    s1, 68(t0)
    lw    s2, 72(t0)
    lw    s3, 76(t0)
    lw    s4, 80(t0)
    lw    s5, 84(t0)
    lw    s6, 88(t0)
    lw    s7, 92(t0)
    lw    s8, 96(t0)
    lw    s9, 100(t0)
    lw    s10, 104(t0)
    lw    s11, 108(t0)

    csrrw t0, mscratch, t0      /* t0 复原成原 t0，mscratch 还回保存区 */
    mret

/* ---------------- 异常：打印后停机 ---------------- */

m_trap_exception:
    li    a1, 0x2038A000

    li    a2, 99                /* 'c' */
    jal   s4, putc_asm
    mv    a0, s0
    jal   s3, hex32

    li    a2, 32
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
