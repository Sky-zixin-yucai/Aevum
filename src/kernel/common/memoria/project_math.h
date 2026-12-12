#ifndef AEVUM_COMMON_MEMORIA_MEM_MATH_H
#define AEVUM_COMMON_MEMORIA_MEM_MATH_H

#include "base_types.h"

/*
 * Fixed point primitives for the cognitive layer.
 *
 * These are deliberately exact-by-construction rather than table driven:
 * a 2^k expansion gives an accurate exp, and sigmoid/tanh are derived from
 * it.  That keeps the module small in flash, gives the same result on host
 * and target, and leaves no table to regenerate when the dimensions change.
 */
mem_fx mem_div(mem_fx a, mem_fx b);

/*
 * 64/32 division.  rv32im has no 64-bit divide, and the freestanding kernel
 * does not link compiler-rt, so the core brings its own restoring divider
 * instead of emitting __divdi3/__udivdi3 calls.
 */
mem_i64 mem_div64(mem_i64 a, mem_u32 b);
mem_fx mem_sqrt(mem_fx x);
mem_fx mem_exp(mem_fx x);
mem_fx mem_sigmoid(mem_fx x);
mem_fx mem_tanh(mem_fx x);
mem_fx mem_gelu(mem_fx x);
mem_fx mem_relu(mem_fx x);
mem_fx mem_clamp(mem_fx x, mem_fx lo, mem_fx hi);

/* L2 norm of a vector, used for branch share and cosine similarity. */
mem_fx mem_norm(const mem_fx *v, unsigned int n);

/* x / (rms(x) + eps), in place.  eps is in Q16.16 as well. */
void mem_rms_norm(mem_fx *v, unsigned int n, mem_fx eps);

/*
 * 随机源。全项目只有这两条式子，状态由调用方各自持有——所以原来七处内联
 * 现在只有一份实现，而每条随机序列与改之前逐位相同。
 *   lcg_a：1664525 / 1013904223，语言核的权重初始化与注意力扰动用它。
 *   lcg_b：1103515245 / 12345，动作核的探索噪声用它。
 */
static inline mem_u32 mem_lcg_a(mem_u32 s)
{
    return s * 1664525u + 1013904223u;
}

static inline mem_u32 mem_lcg_b(mem_u32 s)
{
    return s * 1103515245u + 12345u;
}

/*
 * 矩阵 × 向量：全项目只有这一份。
 *
 * 原来三处各写各的：ring 的 mat_vec（Q16.16，逐项 >>16）、语言核的切片点积
 * （Q20，逐项 >>20）、动作核的价值头（逐项 /65536）。它们是同一件事，
 * 只是权重的定点位数不同。这里把位数做成参数 shift：
 *   Q16.16 传 MEM_FX_BITS，语言核的 Q20 传 20。
 * 顺序与原写法一致——int64 累加、每项先右移、最后饱和，所以逐位不变。
 */
void mem_linear(mem_fx *out, const mem_fx *w, const mem_fx *b,
                const mem_fx *x, mem_u32 n_out, mem_u32 n_in, mem_u32 shift);

/*
 * 1 号 语义入口：全项目唯一的嵌入实现，行为与语言都从这一份进。
 * 两路各自投影再相加（不并塞），最后 tanh 一次；词那一路不接时传全空，
 * 结果与从前的 18→16 投影逐位相同。参数含义见 project_math.c 的注释。
 */
void mem_emb_run(mem_fx *h, mem_u32 dim,
                 const mem_fx *wc, const mem_fx *bc, const mem_fx *cont, mem_u32 nc,
                 const mem_fx *wv, const mem_fx *bv, mem_u32 nv,
                 const mem_fx *tab, mem_u32 tabw, const unsigned short *ids,
                 mem_u32 nids, const unsigned int *perm, const mem_fx *pos,
                 mem_u32 shift);

/*
 * 同一个"id → 向量"的实现，按位置各写一格（不求和）。语言核的窗口摊开走这条。
 */
void mem_emb_place(mem_fx *dst, mem_u32 width, const mem_fx *tab, mem_u32 tabw,
                   const unsigned short *ids, mem_u32 nids,
                   const unsigned int *perm, const mem_fx *pos);

/*
 * 2 号 网络层：卷积 → 三值网络之间唯一的 LAG 接法。
 * 子核响应按滞后分三份（Q/K/V 各两个滞后），三段按 V→K→Q 依次接。
 */
void mem_net_lag(mem_fx *q, mem_fx *k, mem_fx *v,
                 const mem_fx *sub,
                 const unsigned int *sq, const unsigned int *sk,
                 const unsigned int *sv, mem_u32 ns,
                 const mem_fx *wq, const mem_fx *wk, const mem_fx *wv,
                 const mem_fx *mk, const mem_fx *mq, mem_u32 dim);

/*
 * i64 进 32 位定点的两种收口。原来 act 与 att 各写一份同名不同义的东西：
 *   sat   ：饱和到 ±1.0，动作核的输出用它；
 *   trunc ：只截位、不饱和，注意力里的矩阵中间量用它（帽子早就拆了）。
 */
static inline mem_fx mem_sat64(mem_i64 v)
{
    if (v > MEM_FX_ONE)
        return MEM_FX_ONE;
    if (v < -MEM_FX_ONE)
        return -MEM_FX_ONE;
    return (mem_fx)v;
}

static inline mem_fx mem_trunc64(mem_i64 v)
{
    return (mem_fx)v;
}

#endif
