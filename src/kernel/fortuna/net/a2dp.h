#ifndef FORTUNA_NET_A2DP_H
#define FORTUNA_NET_A2DP_H

#include "types.h"

/*
 * A2DP 源端：L2CAP -> AVDTP -> RTP/SBC。
 *
 * 编码器不在内核里：宿主用 tools/make_sbc.py 把 WAV 编成“帧数 + N 个 SBC 帧”
 * 的定长记录（tools/notify_sbc.bin）。数据不进内核镜像：QEMU 由 -device loader
 * 放到 CLIP_BASE，物理板从 flash 分区映射到同一地址。
 */

/* 媒体模式开关：为 1 时 bt.c 走 A2DP，不再进 HFP。 */
void a2dp_enable(int on);
int a2dp_enabled(void);

/* 与 bt.c 的连接状态挂钩。 */
void a2dp_reset(void);
void a2dp_on_connected(u16 handle);
void a2dp_on_disconnected(void);
void a2dp_poll(void);

/* 0 = 已在放音，1 = 还在协商，2 = 没有流，-1 = 未启用。 */
int a2dp_state(void);

/* 统计：已发出的媒体包数 / 已排到的包序号。 */
int a2dp_stats(u32 *sent, u32 *need);

/* 外部载荷是否就位：0 表示没有加载，非 0 是可用记录数。 */
u32 a2dp_clip_packets(void);

#endif
