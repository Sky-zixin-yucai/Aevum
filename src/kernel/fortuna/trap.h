#ifndef FORTUNA_TRAP_H
#define FORTUNA_TRAP_H

#include "types.h"

/*
 * 必须与 arch/riscv/trap.S 的栈布局一致：
 * regs[0] = x1, ..., regs[30] = x31,
 * sepc 在 124，sstatus 在 128，整帧 144 字节。
 */
struct trap_frame {
    u32 regs[31];
    u32 sepc;
    u32 sstatus;
    u32 pad[3];
};

_Static_assert(sizeof(struct trap_frame) == 144u,
               "trap frame must match arch/riscv/trap.S");
_Static_assert(__builtin_offsetof(struct trap_frame, sepc) == 124u,
               "sepc offset must match arch/riscv/trap.S");
_Static_assert(__builtin_offsetof(struct trap_frame, sstatus) == 128u,
               "sstatus offset must match arch/riscv/trap.S");
_Static_assert(__builtin_offsetof(struct trap_frame, pad[1]) == 136u,
               "pad[1] offset must match arch/riscv/trap.S");

void trap_init(void);
void timer_start(void);

#endif
