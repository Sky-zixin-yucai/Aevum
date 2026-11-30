/*
 * S-mode trap entry.
 *
 * 每个线程有自己的 4 KiB 内核栈（BSS 里的 stacks[]）。从 U-mode 进入时，
 * 硬件仍使用用户 sp，trap_entry 用 sscratch 换成内核栈顶；从 S-mode 嵌套
 * 进入时继续用当前内核 sp。
 *
 * 每个 trap frame 保存 x1..x31、sepc、sstatus：
 *   x2 保存陷入前的实际 sp（U-mode 是用户 sp，S-mode 是内核 sp）。
 *   pad[1] 保存该线程内核栈顶，U-mode 返回前写回 sscratch。
 *
 * 为判断来源并在帧分配前保存 t0/t1，先把 x5/x6 暂存到当前栈下方 16 字节，
 * 再读 sstatus.SPP。帧本身 16 字节对齐，trap_handler 可直接调用 C。
 */

#define TF_SIZE 144
#define STASH_SIZE 16

    .section .text, "ax", @progbits
    .globl trap_entry
    .align 4

trap_entry:
    addi sp, sp, -STASH_SIZE
    sw x5, 0(sp)
    sw x6, 4(sp)

    csrr x5, sstatus
    andi x5, x5, 0x100
    bnez x5, .Lfrom_s

    /* U-mode：sscratch 里是内核栈顶，交换后把用户 sp 留在 sscratch。 */
    csrrw sp, sscratch, sp
    addi sp, sp, -TF_SIZE

    csrr x5, sscratch              /* 用户 stash 地址 */
    addi x6, x5, STASH_SIZE
    sw x6, 4(sp)                    /* 原始用户 sp */

    lw x6, 0(x5)
    sw x6, 16(sp)                   /* 原始 t0 */
    lw x6, 4(x5)
    sw x6, 20(sp)                   /* 原始 t1 */

    addi x6, sp, TF_SIZE + STASH_SIZE
    sw x6, 136(sp)                  /* pad[1]：内核栈顶 */
    j .Lsave_rest

.Lfrom_s:
    addi sp, sp, -TF_SIZE

    addi x6, sp, TF_SIZE + STASH_SIZE
    sw x6, 4(sp)                    /* 原始内核 sp */
    lw x6, TF_SIZE + 4(sp)
    sw x6, 20(sp)                   /* 原始 t1 */
    lw x6, TF_SIZE + 0(sp)
    sw x6, 16(sp)                   /* 原始 t0 */

    addi x6, sp, TF_SIZE + STASH_SIZE
    sw x6, 136(sp)

.Lsave_rest:
    sw x1, 0(sp)
    sw x3, 8(sp)
    sw x4, 12(sp)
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

    csrr x5, sepc
    sw x5, 124(sp)
    csrr x5, sstatus
    sw x5, 128(sp)

    mv a0, sp
    call trap_handler
    mv sp, a0

    lw x5, 128(sp)
    csrw sstatus, x5
    andi x5, x5, 0x100
    bnez x5, .Lret_s
    lw x6, 136(sp)
    csrw sscratch, x6

.Lret_s:
    lw x5, 124(sp)
    csrw sepc, x5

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

    lw sp, 4(sp)
    sret
