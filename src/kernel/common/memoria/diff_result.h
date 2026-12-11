#ifndef AEVUM_COMMON_MEMORIA_MEM_RING_H
#define AEVUM_COMMON_MEMORIA_MEM_RING_H

#include "base_types.h"
#include "write_hub.h"

/*
 * 环的"差"与"结算"。
 *
 * 一拍结束时要回答的只有一句：这一拍发生了什么结果？
 *   - 到点了（沿）
 *   - 进休息了（沿）
 *   - 撞上了（沿）
 *   - 还贴着（电平）
 *
 * 这些问题以前是三个 if 各问一遍、各记一遍账：一个 if 加奖励计数，
 * 一个 if 给余味，一个 if 结学习。同一个"结果"被三个地方分别解释，
 * 就是三条线。这里合成一处：判定一次，结算一次，账只有一份。
 *
 * 纯函数：不读全局，不写全局。上一拍的状态由调用方交进来。
 */

struct ring_now {
    mem_u32 arrived; /* 本拍 inst.arrived 电平 */
    mem_u32 rest;    /* 本拍心情是不是 REST */
    mem_u32 touch;   /* 本拍 hit 电平 */
};

struct ring_prev {
    mem_u32 was_arrived;
    mem_u32 was_rest;
    mem_u32 touch;
};

struct ring_result {
    mem_u32 arrived;  /* 沿：这一拍刚到 */
    mem_u32 rested;   /* 沿：这一拍刚进休息 */
    mem_u32 hit;      /* 沿：这一拍刚撞上 */
    mem_u32 touching; /* 电平：这一拍照旧贴着 */
};

/* 判定：只看沿，不看持续。贴树磨二十拍是一件痛，不是二十件。 */
void ring_result(const struct ring_now *now, const struct ring_prev *prev,
                 struct ring_result *res);

/*
 * 结算：一份结果，三本账。
 *   rewards  本次给了几分（到点、进休息各一分）
 *   pulse    余味该设成几拍（有结果给 30，没有给 0）
 *   hits     本次记了几次撞
 * 学习走统一入口：动作迹与心情评分同时结账（act_on=0 时不学，只记账）。
 */
struct ring_ledger {
    mem_u32 rewards;
    mem_u32 pulse;
    mem_u32 hits;
    mem_u32 lang;  /* 这一拍有没有字真值（有就是语言学了一次） */
};

void ring_ledger(const struct ring_result *res, mem_u32 act_on,
                 mem_u32 has_lang, struct ring_ledger *led);

#endif
