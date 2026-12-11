#ifndef AEVUM_COMMON_MEMORIA_MEM_TICK_H
#define AEVUM_COMMON_MEMORIA_MEM_TICK_H

#include "base_types.h"

/*
 * 把核的固定步长与外面的可变帧率分开。
 *
 * 核要的是等距的 10 Hz：每步 100 ms，不多不少。外面的时间从不等距——浏览器
 * 一帧 16.7 ms，渲染忙的时候一帧 300 ms；内核里一次中断风暴也能让 10 ms 的
 * 任务睡过去。如果让核"来一次算一次"，它的时间就跟着外面的抖动走：同样一段
 * 真实时间，跑得快时步数多、跑得慢时步数少，核的经历与真实世界对不上，而且
 * 对不上多少没人知道。
 *
 * 这里从单调时间戳推：真实过了多少时间，就该跑多少步。差值就是这一拍要补的
 * 步数。补步数有上限——一次卡顿三秒不该让核在下一帧连跑三十步，那会把卡顿
 * 变成抽搐。超出上限的那部分时间记进 skipped，不假装自己跑过：时间被丢掉是
 * 事实，必须能被看见。丢掉之后永久退出计算，不会被下一拍重新要求补上。
 *
 * 只认单调时钟。调用方传进来的 now_us 必须不回退；真回退了也不崩，记一次
 * 异常然后当这一拍没事发生。
 */
struct mem_tick {
    mem_u64 start_us;
    mem_u64 period_us;
    mem_u64 steps;      /* 已经结算的步数 */
    mem_u64 skipped_us; /* 因为补步上限被丢掉的时间，永久退出 */
    mem_u64 lag_sum_us; /* 结算后仍落后的时间累计 */
    mem_u32 catchup;    /* 单次最多补几步 */
    mem_u32 overruns;   /* 触发补步上限的次数 */
    mem_u32 max_due;    /* 单次最多补了几步 */
    mem_u32 max_lag_us; /* 单次结算后最大落后 */
    mem_u32 samples;    /* sync 调用次数 */
    mem_u32 regress;    /* 时钟回退次数 */
    mem_u8 primed;      /* 第一次 sync 只对表，不跑 */
};

void mem_tick_init(struct mem_tick *t, mem_u32 hz, mem_u32 catchup);

/* 用单调时钟喂它。返回这一拍应该跑几步，0 表示还不够一步。 */
mem_u32 mem_tick_sync(struct mem_tick *t, mem_u64 now_us);

/* 当前落后真实时间多少。正常应小于一个周期；大于就是有步没补。 */
mem_u64 mem_tick_lag_us(const struct mem_tick *t, mem_u64 now_us);

#endif
