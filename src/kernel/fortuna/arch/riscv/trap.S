/*
 * S-mode trap entry.
 *
 * 每个线程的栈上保存一份完整 trap frame：
 *   x1..x31（x2 保存陷入时的 sp，仅作记录）
 *   sepc
 *   sstatus
 *
 * trap_handler() 返回下一个要恢复的 frame 指针，实现调度切换。
 */

#define TF_SIZE 144

    .section .text, "ax", @progbits
    .globl trap_entry
    .align 4

trap_entry:
    addi sp, sp, -TF_SIZE

    sw x1, 0(sp)
    sw x3, 8(sp)
    sw x4, 12(sp)
    sw x5, 16(sp)
    sw x6, 20(sp)
    sw x7, 24(sp)
    sw x8, 28(sp)
    sw x9, 32(sp)
    sw x10, 36(sp)
    sw x11, 40(sp)
    sw x12, 44(sp)
    sw x13, 48(sp)
    sw x14, 52(sp)
    sw x15, 56(sp)
    sw x16, 60(sp)
    sw x17, 64(sp)
    sw x18, 68(sp)
    sw x19, 72(sp)
    sw x20, 76(sp)
    sw x21, 80(sp)
    sw x22, 84(sp)
    sw x23, 88(sp)
    sw x24, 92(sp)
    sw x25, 96(sp)
    sw x26, 100(sp)
    sw x27, 104(sp)
    sw x28, 108(sp)
    sw x29, 112(sp)
    sw x30, 116(sp)
    sw x31, 120(sp)

    addi x5, sp, TF_SIZE
    sw x5, 4(sp)

    csrr x5, sepc
    sw x5, 124(sp)
    csrr x5, sstatus
    sw x5, 128(sp)

    mv a0, sp
    call trap_handler
    mv sp, a0

    lw x5, 124(sp)
    csrw sepc, x5
    lw x5, 128(sp)
    csrw sstatus, x5

    lw x1, 0(sp)
    lw x3, 8(sp)
    lw x4, 12(sp)
    lw x5, 16(sp)
    lw x6, 20(sp)
    lw x7, 24(sp)
    lw x8, 28(sp)
    lw x9, 32(sp)
    lw x10, 36(sp)
    lw x11, 40(sp)
    lw x12, 44(sp)
    lw x13, 48(sp)
    lw x14, 52(sp)
    lw x15, 56(sp)
    lw x16, 60(sp)
    lw x17, 64(sp)
    lw x18, 68(sp)
    lw x19, 72(sp)
    lw x20, 76(sp)
    lw x21, 80(sp)
    lw x22, 84(sp)
    lw x23, 88(sp)
    lw x24, 92(sp)
    lw x25, 96(sp)
    lw x26, 100(sp)
    lw x27, 104(sp)
    lw x28, 108(sp)
    lw x29, 112(sp)
    lw x30, 116(sp)
    lw x31, 120(sp)

    addi sp, sp, TF_SIZE
    sret
