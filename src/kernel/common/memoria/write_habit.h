#ifndef AEVUM_COMMON_MEMORIA_MEM_HABIT_H
#define AEVUM_COMMON_MEMORIA_MEM_HABIT_H

#include "base_types.h"

/*
 * 熟悉机制。新生的核被同一个东西吓到，第二次还吓，第十次就不该还吓成那样；
 * 隔了很久再遇到，反应要回来一点。这条曲线只作用在输入侧，不动 W[6][8]：
 * 六个状态的权重是可解释的资产，习惯化不该把它变成一张会自己变形的表。
 *
 * 八个槽，每个槽记一件事：
 *   id     调用方给的刺激标识，0 表示空槽
 *   h      当前敏感度，1.0 全新，低到 floor 就是麻木了
 *   floor  这一类刺激的习惯化地板，碰撞会把它抬高（见下）
 *   last   最后一次出现的步号，0 表示从未；挤槽时挑它最小的
 *
 * 两个时间常数故意差四倍，且都落在十几秒到一分钟：
 *   暴露 1/128 每步，10 Hz 下约 12.8 秒
 *   恢复 1/512 每步，10 Hz 下约 51.2 秒
 * 快的那条是"见过几次就不稀奇"，慢的那条是"久了才淡"。若两条同档，槽会
 * 在刺激时隐时现的边界上发抖。
 *
 * 痛觉优先：碰撞把当时在场刺激的 floor 顶上去，于是那一类东西再也习惯化不
 * 到麻木。没有这一条，养得越久越不怕撞，正好是反的。
 */

#define MEM_STIM 8

/* 每步向目标逼近的份额，1/128 与 1/512，用 Q16.16 表示。 */
#define MEM_HABIT_EXPOSE_RATE ((mem_fx)512)
#define MEM_HABIT_RECOVER_RATE ((mem_fx)128)

/* 地板与碰撞。 */
#define MEM_HABIT_FLOOR ((mem_fx)22938)       /* 0.35：习惯化的底 */
#define MEM_HABIT_HIT_RISE ((mem_fx)32768)    /* 撞一下，敏感度顶回去 0.50 */
#define MEM_HABIT_HIT_FLOOR ((mem_fx)16384)   /* 且地板抬高 0.25 */
#define MEM_HABIT_FLOOR_DECAY ((mem_fx)16)    /* 1/4096 每步，约七分钟淡掉 */

struct mem_stim {
    mem_u32 id;
    mem_fx h;
    mem_fx floor;
    mem_u32 last;
};

struct mem_habit {
    struct mem_stim slot[MEM_STIM];
    mem_u32 steps;
    mem_u32 hits;      /* 累计碰撞次数 */
    mem_u32 evicted;   /* 被挤出去的刺激数 */
};

void mem_habit_init(void);
const struct mem_habit *mem_habit_get(void);

/*
 * 走一步。ids[0..n) 是这一步出现的刺激（id 不能为 0），n 可以是 0；impact
 * 是这一步的碰撞强度 0..1，只落在当时在场的刺激上——没看见的东西不该因为
 * 别处撞了一下就变敏感。
 */
const struct mem_habit *mem_habit_step(const mem_u32 *ids, mem_u32 n,
                                       mem_fx impact);

/* 这个刺激此刻的敏感度；没见过的东西永远是 1.0。 */
mem_fx mem_habit_gain(mem_u32 id);

/* 槽的占用数，给日志和测试用。 */
mem_u32 mem_habit_slots(void);

#endif
