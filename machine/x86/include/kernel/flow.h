#ifndef AEVUM_KERNEL_FLOW_H
#define AEVUM_KERNEL_FLOW_H

#include "kernel/types.h"

/*
 * 读盘的分片机。形状照 common/skill/gpu/flow.h 搬：
 *
 *   许诺：flow_open 许下一段盘区间，一个字节都不读；
 *   兑现：flow_take 要一个窗才真的读那片，缺片就是兑现点；
 *   分片：片 64 KiB，各占片池一个槽，槽与槽之间不共享可变状态；
 *   环：一次能发八条链同时在飞（VIRTIO_BLK_DEPTH），读跑到设备里，内核不搬字节；
 *   命中：已经驻留的片直接给指针，不再碰端口。
 *
 * 窗是 64 字（128 B），与训练语料一窗一致；一片 64 KiB 装 512 窗。
 * 只有 virtio 盘有批量与排队能力，ATA 走单扇区，不接入这里。
 */

#define FLOW_WIN_BYTES 128u

struct flow_stat {
    u32 windows;    /* 已兑现的窗 */
    u32 shards;     /* 发起过的片读（真正读盘的次数） */
    u32 hits;       /* 窗命中已驻留的片 */
    u32 misses;     /* 窗需要领片 */
    u32 depth;      /* 环深 */
    u32 ms;         /* 最近一次 bench 的耗时 */
    u32 mb_s;       /* 最近一次 bench 的 MB/s */
    u32 win_s;      /* 最近一次 bench 的窗/秒 */
};

int flow_init(void);
int flow_open(u32 lba, u32 sectors);
int flow_take(const u8 **win);
int flow_bench(u32 mb);
const struct flow_stat *flow_stats(void);

#endif
