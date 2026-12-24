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

#define VIRTIO_BLK_DEPTH 8

int  virtio_blk_init(void);
int  virtio_blk_read(u32 sector, void *buf);
int  virtio_blk_write(u32 sector, const void *buf);

/*
 * 多扇区 + 排队。一次请求可以带 sectors 个连续扇区（设备按 desc len 搬），
 * 最多 VIRTIO_BLK_DEPTH 个请求同时在飞：submit 只写环和门铃，不等待；
 * reap 收一个完成（不保证顺序）；wait 等指定槽位。
 * 这是分片机要的接口：八条链同时在飞，内核不在数据通路上。
 */
int  virtio_blk_submit_read(u32 sector, void *buf, u32 sectors);
int  virtio_blk_reap(int *slot);
int  virtio_blk_wait(int slot);
int  virtio_blk_read_multi(u32 sector, void *buf, u32 sectors);
u64  virtio_blk_capacity(void);
int  virtio_blk_ready(void);
u16  virtio_blk_io(void);

/* 交棒前把 virtqueue 还给 SeaBIOS（它 POST 时就挂好了自己的环，详见 virtio_blk.c）。 */
void virtio_blk_handback(void);

#endif
