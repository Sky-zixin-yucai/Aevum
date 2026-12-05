#ifndef AEVUM_COMMON_MEMORIA_MEM_WEIGHTS_H
#define AEVUM_COMMON_MEMORIA_MEM_WEIGHTS_H

#include "mem_types.h"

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

#define MEM_DIM 16
#define MEM_HID 32
#define MEM_HID_MAX 64
#define MEM_SUBNETS 3
#define MEM_UNITS 1
#define MEM_UNITS_MAX 3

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
};

/* Structural prior: deterministic, seed-fixed, no dataset involved. */
void mem_weights_init(struct mem_weights *w);
const struct mem_weights *mem_weights_get(void);
mem_u32 mem_weights_bytes(void);

#endif
