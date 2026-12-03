    .section .text
    .globl _start
_start:
    la t0, m_trap
    csrw mtvec, t0
    li t0, 7
    csrw mcounteren, t0
    li t0, 0xfffffdff
    csrw medeleg, t0
    li t0, -1
    csrw mideleg, t0
    li t0, 0x1800
    csrc mstatus, t0
    li t0, 0x800
    csrs mstatus, t0
    li t0, 0x80
    csrs mie, t0
    li t0, 0x8
    csrs mstatus, t0
    li t0, 0x80100000
    csrw mscratch, t0
    li t0, 0x80200000
    csrw mepc, t0
    li t0, 0xffffffff
    csrw pmpaddr0, t0
    li t0, 0x0f
    csrw pmpcfg0, t0
    mret

    .org 0x100
m_trap:
    /* M-mode 没有独立栈，借用 mscratch 保存进入前的 sp。 */
    csrrw sp, mscratch, sp
    addi sp, sp, -16
    sw t0, 0(sp)
    sw t1, 4(sp)
    sw t2, 8(sp)
    csrr t0, mcause
    li t1, 9
    beq t0, t1, sbi_timer
    li t1, 0x80000007
    beq t0, t1, m_timer
1:
    j 1b

sbi_timer:
    csrr t0, mepc
    addi t0, t0, 4
    csrw mepc, t0
    li t0, 0x02004000
    li t1, -1
    sw t1, 0(t0)
    sw a1, 4(t0)
    sw a0, 0(t0)
    li t0, 0x20
    csrc mip, t0
    j m_ret

m_timer:
    li t0, 0x02004000
    li t1, -1
    sw t1, 0(t0)
    sw t1, 4(t0)
    /* Renode 不实现 STIP 注入，用 SSIP 把节拍转发给 S-mode。 */
    li t0, 0x2
    csrs mip, t0

m_ret:
    lw t2, 8(sp)
    lw t1, 4(sp)
    lw t0, 0(sp)
    addi sp, sp, 16
    csrrw sp, mscratch, sp
    mret
