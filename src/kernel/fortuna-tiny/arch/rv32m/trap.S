    .section .text, "ax", @progbits
    .global trap_entry
    .type trap_entry, @function

/*
 * Trap frame layout must match trap_frame_t in trap.h.
 * x1..x31 occupy 0..120, mcause 124, mepc 128, mstatus 132.  The frame is
 * 144 bytes so the stack stays 16-byte aligned.  x2 is reconstructed from
 * sp+144 and therefore holds the interrupted stack pointer.
 */
trap_entry:
    addi sp, sp, -144

    /*
     * Save the interrupted t0 before borrowing it to reconstruct the
     * interrupted sp.  x2 must hold the original stack pointer, not the
     * address of the trap frame.
     */
    sw x5,  16(sp)
    addi t0, sp, 144
    sw x1,   0(sp)
    sw t0,   4(sp)
    sw x3,   8(sp)
    sw x4,  12(sp)
    sw x6,  20(sp)
    sw x7,  24(sp)
    sw x8,  28(sp)
    sw x9,  32(sp)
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
    sw x26,100(sp)
    sw x27,104(sp)
    sw x28,108(sp)
    sw x29,112(sp)
    sw x30,116(sp)
    sw x31,120(sp)

    csrr t0, mcause
    sw t0, 124(sp)
    csrr t0, mepc
    sw t0, 128(sp)
    csrr t0, mstatus
    sw t0, 132(sp)

    mv a0, sp
    call trap_handler
    /*
     * A yielding trap returns the next task's saved frame.  Switching sp
     * here lets the common epilogue restore that task and mret into it.
     */
    mv sp, a0

    lw t0, 132(sp)
    csrw mstatus, t0
    lw t0, 128(sp)
    csrw mepc, t0

    lw x1,   0(sp)
    /* x2 is restored from the saved original sp at the end. */
    lw x3,   8(sp)
    lw x4,  12(sp)
    lw x5,  16(sp)
    lw x6,  20(sp)
    lw x7,  24(sp)
    lw x8,  28(sp)
    lw x9,  32(sp)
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
    lw x26,100(sp)
    lw x27,104(sp)
    lw x28,108(sp)
    lw x29,112(sp)
    lw x30,116(sp)
    lw x31,120(sp)

    lw sp,   4(sp)
    mret

    .size trap_entry, . - trap_entry
