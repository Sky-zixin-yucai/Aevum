#ifndef FORTUNA_PLATFORM_QEMU_VIRT_H
#define FORTUNA_PLATFORM_QEMU_VIRT_H

/*
 * QEMU virt：DRAM 从 0x80000000 起，OpenSBI 占前 2 MiB，
 * 内核在 0x80200000、S-mode。
 */

/* 物理内存起点；内核只映射它上面连续的大页。 */
#define PLATFORM_RAM_BASE 0x80000000u

/*
 * 内核直接映射的 DRAM 大页数，每页 4 MiB，共 16 MiB。
 * 分片机存储与每台分片机的静态页都在 BSS 里，映射少了会在访问池尾时
 * 直接掉进无处理器的 S-mode page fault。
 */
#define PLATFORM_KERNEL_MAP_PAGES 4u

/* 页池直接开在 BSS 里：QEMU 的 DRAM 够放，不需要另找一段物理内存。 */
#define PLATFORM_POOL_STATIC 1

/* NS16550A 在 0x10000000，IRQ 10。 */
#define PLATFORM_UART_BASE 0x10000000u
#define PLATFORM_UART_IRQ 10u

/* PLIC 在 0x0c000000，S-mode 用 context 1。 */
#define PLATFORM_PLIC_BASE 0x0c000000u
#define PLATFORM_PLIC_CONTEXT 1u

#endif
