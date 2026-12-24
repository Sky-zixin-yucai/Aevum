#ifndef AEVUM_ARCH_X86_IO_H
#define AEVUM_ARCH_X86_IO_H

#include "kernel/types.h"

/* x86 端口 I/O 的唯一实现点。热路径（vsync/串口）必须内联，避免每次端口读都走 call。 */
static inline u8 port_inb(u16 port)
{
    u8 value;
    __asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void port_outb(u16 port, u8 value)
{
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline u16 port_inw(u16 port)
{
    u16 value;
    __asm__ __volatile__("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

/* 连续读同一端口：ATA 的 PIO 数据搬运走这条，一次一个 16 位字。 */
static inline void port_insw(u16 port, u16 *dst, u32 words)
{
    __asm__ __volatile__("cld; rep insw"
                         : "+D"(dst), "+c"(words)
                         : "d"(port)
                         : "memory");
}

static inline void port_outw(u16 port, u16 value)
{
    __asm__ __volatile__("outw %0, %1" : : "a"(value), "Nd"(port));
}

/* 32 位端口：PCI 配置空间（0xCF8/0xCFC）和 virtio legacy 的
 * features / queue_pfn 都是 32 位寄存器，必须一次读写，不能拆成两个 8 位。 */
static inline u32 port_inl(u16 port)
{
    u32 value;
    __asm__ __volatile__("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void port_outl(u16 port, u32 value)
{
    __asm__ __volatile__("outl %0, %1" : : "a"(value), "Nd"(port));
}

#endif
