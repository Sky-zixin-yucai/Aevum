#ifndef FORTUNA_SBI_H
#define FORTUNA_SBI_H

#include "types.h"

#define SBI_EXT_TIME 0x54494D45u

static inline u32 sbi_set_timer(u64 time)
{
    register u32 a0 asm("a0") = (u32)time;
    register u32 a1 asm("a1") = (u32)(time >> 32);
    register u32 a7 asm("a7") = SBI_EXT_TIME;

    __asm__ volatile("li a6, 0\n\t"
                     "ecall"
                     : "+r"(a0), "+r"(a1)
                     : "r"(a7)
                     : "a6", "memory");
    return a0;
}

static inline u64 rdtime(void)
{
    u32 hi;
    u32 lo;

    __asm__ volatile("rdtimeh %0\n\t"
                     "rdtime %1"
                     : "=r"(hi), "=r"(lo));
    return ((u64)hi << 32) | lo;
}

#endif
