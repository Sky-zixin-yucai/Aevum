#ifndef AEVUM_CONFIG_MEMORY_H
#define AEVUM_CONFIG_MEMORY_H

/*
 * 物理内存布局。boot.asm 建立 0~4MB 恒等映射；240 个扇区先读到 0x80000，
 * 开分页后在 32 位下搬到 0x100000。内核因此住在 1 MiB 起，BSS 一直长到
 * 0x200000（内核栈池）之前都有空间，不再压 EBDA（0x9FC00）和 VGA（0xA0000）。
 * 地址是跨模块共享常量，只允许本文件定义。
 */
#define AEVUM_KERNEL_BASE       0x00100000u
#define AEVUM_KERNEL_END        0x001FF000u
#define AEVUM_STACK_P1          0x00200000u
#define AEVUM_STACK_P2          0x0000A000u
#define AEVUM_STACK_IDLE        0x0000B000u
#define AEVUM_STACK_MAIN        0x0000C000u
#define AEVUM_STACK_PROBE       0x0000D000u
#define AEVUM_STACK_DUEL_A      0x0000E000u
#define AEVUM_STACK_DUEL_B      0x0000F000u
/*
 * 用户进程内核栈池：0x200000..0x20C000 共 12 个 4KB 槽。
 * 槽 0 的 top 是 0x201000，槽 11 的 top 是 0x20C000；control 的静态栈
 * 停在 0x1FF000..0x200000，不占池内空间。容量与 process 槽位解耦，
 * 由 kernel/task/stack 位图分配/释放。
 */
#define AEVUM_KSTACK_BASE      0x00200000u
#define AEVUM_KSTACK_COUNT     12
#define AEVUM_TASK_STACK_MIN    0x00008000u
#define AEVUM_TASK_STACK_MAX    0x0020C000u
#define AEVUM_TASK_STACK_SIZE   0x00001000u
#define AEVUM_PAGE_SIZE         0x00001000u
#define AEVUM_FPU_STATE_SIZE    0x00000200u
#define AEVUM_TASK_STACK_USABLE (AEVUM_TASK_STACK_SIZE - AEVUM_FPU_STATE_SIZE)
#define AEVUM_VGA_PHYS          0x000B8000u
/*
 * P15：VBE 1280x800x32 文本栅格。
 * 字模：boot 在实模式下用 int10/AX=1130 取 8x16 ROM 字模，落到 0x1000..0x1FFF；
 * 内核 vbe_init() 立刻拷进 BSS，随后 0x1000 交还 BIOS，不再引用。
 * 帧缓冲：QEMU stdvga 的 BAR0，1280x800x32 = 4,096,000 B，刚好铺满一个 4MB 窗口
 * （1000 个 4KB 页），页表页放在 0x1B000。
 */
#define AEVUM_VBE_FONT_BUF      0x00001000u
#define AEVUM_VBE_FONT_BYTES    4096u
#define AEVUM_VBE_PT            0x0001B000u
#define AEVUM_KERNEL_PD          0x00010000u
#define AEVUM_KERNEL_PT          0x00011000u
/* 内核态 #PF 恢复专用：PDE 1 的页表与一张诊断页，位于 IDT 与影子显存之间。 */
#define AEVUM_KERNEL_PF_PT       0x00013000u
#define AEVUM_KERNEL_PF_PAGE     0x00014000u
/* P13.2：0xFEC00000..0xFF000000 的 4MB MMIO 窗口（IOAPIC/HPET/LAPIC）。 */
#define AEVUM_KERNEL_MMIO_PT     0x00015000u
#define AEVUM_KERNEL_MMIO_BASE   0xFEC00000u
#define AEVUM_KERNEL_MMIO_PDE    0x000003FBu
#define AEVUM_PF_PROBE_VA        0x00400000u
#define AEVUM_SHADOW            0x00020000u
#define AEVUM_FRAME_SNAP        0x00030000u
/*
 * virtio-blk 队列区：紧接 MMIO 页表页之后，0x16000..0x19FFF 共 40KB。
 * 原先借用 0x30000（串口帧快照的起点）：面板页和机械臂渲染互斥，实际没写坏过，
 * 但两个结构共用一个起点等于谁都不是 owner。单独划出来后队列跨度
 * （desc 4KB + avail 1KB + used 到 0x18804）仍落在 0x16000..0x19FFF 内。
 */
#define AEVUM_VIRTIO_VQ         0x00016000u

/*
 * 分片机片池：PDE 2（8..12 MiB），页表页 0x1A000，片 64 KiB，共 64 片。
 * 64 × 64 KiB = 4 MiB，正好铺满一个 PDE 的窗口；不属于用户页池、内核栈池和
 * #PF 诊断页，零 BSS 开销。0..4 MiB 恒等映射之外只加这一条 PDE。
 */
#define AEVUM_FLOW_PT           0x0001A000u
#define AEVUM_FLOW_PDE          2u
#define AEVUM_FLOW_POOL         0x00800000u
#define AEVUM_FLOW_SHARD_BYTES  0x00010000u
#define AEVUM_FLOW_SHARDS       64

/* 用户地址空间：每进程一套 PD/PT 和 VMA 映射，物理页从全局页池分配。 */
#define AEVUM_AS_BASE           0x00040000u
#define AEVUM_AS_STRIDE         0x00006000u
#define AEVUM_AS_MAX            12
#define AEVUM_USER_VA_BASE      0x00400000u
#define AEVUM_USER_CODE_VA      0x00400000u
#define AEVUM_USER_DATA_VA      0x00401000u
#define AEVUM_USER_GUARD_VA     0x00402000u
#define AEVUM_USER_STACK_VA     0x00403000u
#define AEVUM_USER_CONTROL_VA   0x00404000u
#define AEVUM_USER_STACK_TOP    0x00404000u
#define AEVUM_USER_HEAP_VA      0x00405000u
#define AEVUM_USER_HEAP_MAX     0x00410000u
#define AEVUM_USER_VMA_MAX      8

/*
 * 用户页物理池：内核镜像、VGA/BIOS ROM 影子、任务栈之外的空闲区。
 * 0x220000..0x32EFFF 共 255 页，位于 0..4MB 恒等映射内。
 * 原来是 0x100000..0x1FF000，正好压在 SeaBIOS 的 high zone 上：内核把这些页
 * 清零后，BIOS 自己的运行时数据被擦掉，交棒回 int13/int10/int12 全部失效
 * （实模式中断通道还在，只是 handler 拿不到自己的数据）。往高挪 1.2MB 避开。
 * 另外避开 0xC0000 起的 VGA BIOS 影子 ROM 和 0x200000..0x20C000 的内核栈池。
 */
#define AEVUM_PHYS_POOL_BASE    0x00220000u
#define AEVUM_PHYS_POOL_END     0x0032F000u

#endif
