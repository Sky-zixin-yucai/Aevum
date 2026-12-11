#ifndef AEVUM_COMMON_MEMORIA_MEM_CAP_H
#define AEVUM_COMMON_MEMORIA_MEM_CAP_H

#include "base_types.h"

/*
 * 一个架构的容量：一条尺子。
 *
 * 记忆核以"单元 × 隐层宽度"计，动作核以"专家 × 基"计。四个数一起读，
 * 成长与回收都在同一拍发生——因为这是一个架构，不是两个可以各长各的模型。
 *
 * 这里不设上限策略：上限是各核自己的编译期常数（MEM_UNITS_MAX、
 * MEM_HID_MAX、act_unit_cap），到了就返回 0，不猜调用方要怎么办。
 */

struct mem_cap {
    mem_u32 units;   /* 记忆核：单元数 */
    mem_u32 width;   /* 记忆核：隐层宽度 */
    mem_u32 experts; /* 动作核：专家数 */
    mem_u32 basis;   /* 动作核：基数（输出前的线性基） */
};

/* 读当前容量。c 可以为空（那就是只查询不取数）。 */
void mem_cap_get(struct mem_cap *c);

/*
 * 两边各长一格：记忆核 +1 单元，动作核 +1 专家。
 * 返回这一拍真长出来的格数（0 / 1 / 2）；到顶的那边不算。
 */
mem_u32 mem_cap_grow(void);

/*
 * 两边各加宽一倍：记忆核隐层 ×2，动作核基 ×2。
 * 返回新的隐层宽度，失败（到顶）返回 0。
 */
mem_u32 mem_cap_widen(void);

/*
 * 两边同拍回收：记忆核清掉重复造成的钝化，动作核修剪白占位置的专家。
 * 由调用方按自己的节奏调一次即可，主干不在 core_step 里自动触发——
 * 回收的时机是外设的意图，回收的规则是主干的能力。
 */
void mem_cap_recycle(void);

#endif
