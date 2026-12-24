#ifndef AEVUM_KERNEL_VIRTIO_BLK_H
#define AEVUM_KERNEL_VIRTIO_BLK_H

#include "kernel/types.h"

/*
 * virtio-blk，传输层走 virtio-pci legacy（1af4:1001，I/O BAR）。
 *
 * 为什么不是 virtio-mmio：Fortuna（RISC-V）那套用 MMIO，基址写死 0x10001000；
 * x86 的 QEMU 机器不提供 virtio-mmio，只有 PCI 形式。
 * virtqueue 本身（desc/avail/used 三环、请求头 16B + 数据 + 1B 状态）
 * 两边完全一致，所以队列逻辑照 Fortuna 的 virtio_blk.c 平移。
 *
 * 能力对齐 Fortuna：init / read / write / capacity / version。
 * 边界也一致：单请求单扇区 512B，不排队、不做多段 I/O、不处理中断驱动完成。
 */

int  virtio_blk_init(void);
int  virtio_blk_read(u32 sector, void *buf);
int  virtio_blk_write(u32 sector, const void *buf);
u64  virtio_blk_capacity(void);
int  virtio_blk_ready(void);
u16  virtio_blk_io(void);

/* 交棒前把 virtqueue 还给 SeaBIOS（它 POST 时就挂好了自己的环，详见 virtio_blk.c）。 */
void virtio_blk_handback(void);

#endif
