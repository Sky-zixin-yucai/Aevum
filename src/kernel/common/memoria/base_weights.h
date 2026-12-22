#ifndef AEVUM_COMMON_MEMORIA_MEM_WEIGHTS_H
#define AEVUM_COMMON_MEMORIA_MEM_WEIGHTS_H

#include "base_types.h"

/*
 * Kernel-scale Memoria.  The shape is the one memora trains offline
 * (gated valve -> three chain units -> tri-balancer -> strata memory), but
 * the width is cut to what a 160 MHz MCU can run at 10 Hz.
 *
 * Two dimensions grow, both inside a compiled arena:
 *   - units: MEM_UNITS start, MEM_UNITS_MAX ceiling.  A newcomer is a
 *     decorrelated twin of unit 0 with a 1% share, so adding one barely moves
 *     the output while the readout gains a second view of the same truth.
 *   - hidden: MEM_HID start, MEM_HID_MAX ceiling.  Widening duplicates the
 *     hidden rows and leaves the new output columns at zero, which keeps the
 *     RMS normaliser's denominator (mean over width) on the same value, so the
 *     widened core computes the same function and only then has room to grow.
 *
 * Size is a compile time arena on purpose: the kernel has no allocator, so
 * "no fixed scale" means "a ceiling you can raise at link time", not
 * "infinite".
 */

/*
 * Tunables that set the arena. Guarded so a board with a small SRAM can cut
 * them at link time (-DMEM_UNITS_MAX=1) instead of editing this file; the
 * arena is what costs bytes, and a board that cannot hold three units still
 * runs exactly the same code with one.
 */
#ifndef MEM_DIM
#define MEM_DIM 16
#endif
#ifndef MEM_HID
#define MEM_HID 32
#endif
#ifndef MEM_HID_MAX
#define MEM_HID_MAX 64
#endif
#ifndef MEM_SUBNETS
#define MEM_SUBNETS 3
#endif
#ifndef MEM_UNITS
#define MEM_UNITS 1
#endif
#ifndef MEM_UNITS_MAX
#define MEM_UNITS_MAX 3
#endif

/* External channels the caller fills, plus the two oscillator channels. */
#define MEM_IN_EXT 16
#define MEM_OSC 2
#define MEM_IN_WIDTH (MEM_IN_EXT + MEM_OSC)

#define MEM_DRIVES 8
#define MEM_DEPTHS 3
#define MEM_SLOTS 3

/* Drive indices, in the order the output projection produces them. */
#define MEM_DRIVE_AROUSAL 0
#define MEM_DRIVE_FATIGUE 1
#define MEM_DRIVE_FOCUS 2
#define MEM_DRIVE_CURIOSITY 3
#define MEM_DRIVE_CAUTION 4
#define MEM_DRIVE_SOCIAL 5
#define MEM_DRIVE_ENERGY 6
#define MEM_DRIVE_BOREDOM 7

struct mem_processor_w {
    /* Rows past the active width stay zero until widening (or learning) fills
     * them; w2 keeps its stride at MEM_HID_MAX so a row copy is a row copy. */
    mem_fx w1[MEM_HID_MAX][MEM_DIM * 3];
    mem_fx b1[MEM_HID_MAX];
    mem_fx w2[MEM_DIM][MEM_HID_MAX];
    mem_fx b2[MEM_DIM];
};

/*
 * One chain unit.  A unit is the part that grows: its three subnets, the
 * order they run in, the q/k/v output weights, and its share of the fused
 * branch.  The valve and the tri-balancer stay shared, because they are
 * fixed sensory transforms of whatever the units produce.
 */
struct mem_unit_w {
    struct mem_processor_w proc[MEM_SUBNETS][3];
    mem_fx unit_w[3];      /* q, k, v output weights: 1.0 / 1.0 / 1.5 */
    mem_fx fuse[3];        /* share of this unit in the fused q/k/v branch */
    mem_u8 order[3];       /* subnet order per position: 0 VKQ, 1 QVK, 2 KQV */
    mem_u8 pad[3];
};

/*
 * 预测头。它预测下一步的两个驱动：energy 与 caution。两个都是"身体与世界
 * 会不会有事"的量，也是最该被提前知道的量。
 *
 * 线性、定点、一步前瞻：这一步先拿真值结算上一步的预测，用误差改权重，再
 * 用这一步的输入生成下一个预测。所以它是延迟一步学的，与真实生物的预测
 * 误差同一个形状。
 *
 * 放在权重里而不是另开一块，是为了让检查点天然成为"能回来的全部"——预测头
 * 长出来的东西和经验一样属于这一个体。它只读驱动、不改驱动。
 */
#define MEM_PRED_TARGETS 2
#define MEM_PRED_IN (MEM_DRIVES + MEM_IN_EXT + 1)   /* 驱动 + 输入 + 偏置 */

struct mem_predict {
    mem_fx w[MEM_PRED_TARGETS][MEM_PRED_IN];
    mem_fx pred[MEM_PRED_TARGETS];   /* 上一步给出的下一步预测 */
    mem_fx err[MEM_PRED_TARGETS];    /* 这一步结算出来的误差，带符号 */
    mem_fx gain[MEM_PRED_TARGETS];   /* 误差绝对值的滑动均值，即评价信号 */
    mem_fx x_prev[MEM_PRED_IN];
    mem_u32 steps;
    mem_u32 trained;                 /* 真正改动过权重的步数 */
    mem_u8 primed;                   /* 0 表示还没有上一步可结算 */
    mem_u8 pad[3];
};

struct mem_weights {
    /* input projection: [external channels | oscillator] -> dim */
    mem_fx in_w[MEM_DIM][MEM_IN_WIDTH];
    mem_fx in_b[MEM_DIM];

    /* gated valve */
    mem_fx gate[3][MEM_DIM];
    mem_fx q1_w[MEM_DIM][MEM_DIM];
    mem_fx q1_b[MEM_DIM];
    mem_fx q2_w[MEM_DIM][MEM_DIM];
    mem_fx q2_b[MEM_DIM];
    mem_fx k_w[MEM_DIM][MEM_DIM];
    mem_fx k_b[MEM_DIM];
    mem_fx v1_w[MEM_DIM][MEM_DIM];
    mem_fx v1_b[MEM_DIM];
    mem_fx v2_w[MEM_DIM][MEM_DIM];
    mem_fx v2_b[MEM_DIM];

    /* chain units: the part that grows */
    struct mem_unit_w unit[MEM_UNITS_MAX];
    mem_u32 units;        /* active units, 1..MEM_UNITS_MAX */
    mem_u32 hid;          /* active hidden width, MEM_HID..MEM_HID_MAX */
    mem_fx subnet_res;    /* residual inside a subnet, 0.1 offline */
    mem_fx unit_res;      /* residual from unit input to output, 0.1 */

    /* tri-balancer: three private transforms plus three pre-sigmoid scalars */
    mem_fx tri_w[3][MEM_DIM][MEM_DIM];
    mem_fx tri_b[3][MEM_DIM];
    mem_fx tri_gate[3];

    /* output projection to the drive vector */
    mem_fx out_w[MEM_DRIVES][MEM_DIM];
    mem_fx out_b[MEM_DRIVES];

    /* 预测头：长出来的部分，跟着权重走 */
    struct mem_predict predict;
};

/* Structural prior: deterministic, seed-fixed, no dataset involved. */
void mem_weights_init(struct mem_weights *w);
const struct mem_weights *mem_weights_get(void);
mem_u32 mem_weights_bytes(void);

#endif
