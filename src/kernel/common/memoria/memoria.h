#ifndef AEVUM_COMMON_MEMORIA_MEMORIA_H
#define AEVUM_COMMON_MEMORIA_MEMORIA_H

#include "mem_types.h"
#include "mem_weights.h"

/*
 * The cognitive core.  One step is one "thought": the input vector is the
 * kernel's own truth (ticks, link state, queue pressure, load), the output is
 * a drive vector in [0,1] that a caller turns into behaviour.  Nothing here
 * knows about Bluetooth, files or the scheduler; the embedding is the
 * driver's job, so the same core can be linked into a host test, a user
 * program, or the kernel.
 *
 * Not reentrant: one core instance, one caller.  All state is static.
 */
struct mem_input {
    /*
     * 0  uptime phase, 0..1 saw over a minute
     * 1  tick jitter, -1..1 (lateness of the cognitive cadence)
     * 2  link up, 0/1
     * 3  audio streaming, 0/1
     * 4  packet rate, 0..1 against the nominal rate
     * 5  receive backlog, 0..1
     * 6  process load, 0..1
     * 7  thread load, 0..1
     * 8  disk activity, 0..1
     * 9  error pressure, 0..1
     * 10 link churn, 0..1
     * 11 bias, 1.0
     * 12..15 previous arousal/fatigue/focus/curiosity, owned by the core
     */
    mem_fx ch[MEM_IN_EXT];
};

struct mem_report {
    mem_fx drives[MEM_DRIVES];
    mem_fx density;              /* branch balance, 0..1 */
    mem_fx energy[MEM_DEPTHS];   /* mean strata energy per depth */
    mem_fx q_mean;
    mem_fx v_mean;
    mem_u32 steps;
};

/*
 * Plasticity state.  The core boots frozen so every host test stays bit exact;
 * a caller that wants behaviour to emerge turns it on (the kernel does).
 *
 * Two mechanisms, deliberately at different time scales:
 *   - synaptic adaptation ("habituation"), ~1 s: a channel that keeps saying
 *     the same thing loses weight, a channel that changes regains it.
 *   - readout Hebbian, ~minutes: the last projection follows the covariance
 *     between the fused state and a drive being above its rest value, gated by
 *     novelty so a static world stops teaching.  Rows keep their prior L1, so
 *     the readout reshapes instead of saturating.
 */
struct mem_plasticity {
    mem_u32 on;
    mem_u32 hebb_steps;      /* steps that actually moved the weights */
    mem_fx habituation;      /* mean adapter level, 0..1 */
    mem_fx novelty;          /* last novelty, 0..1 */
    mem_fx drift;            /* readout distance from its prior, 0..1 */
};

void mem_init(void);
void mem_reset(void);
void mem_step(const struct mem_input *in, struct mem_report *out);
const struct mem_report *mem_last_report(void);
const char *mem_drive_name(unsigned int drive);

void mem_plasticity_set(mem_u32 on);
const struct mem_plasticity *mem_plasticity_get(void);

/*
 * Growth.  The core starts at MEM_UNITS and can be raised, one unit at a time,
 * up to MEM_UNITS_MAX.  A new unit enters as a 2% partner of the incumbent, so
 * whatever the old unit had learned still drives the output; the ceiling is a
 * link time number (the kernel has no allocator), not a behavioural one.
 */
mem_u32 mem_units(void);
mem_u32 mem_units_max(void);
int mem_grow_unit(void);     /* new unit count, or -1 at the ceiling */

/*
 * Width growth.  Doubling the hidden block duplicates its rows and leaves the
 * new output columns at zero, so the core computes the same function before
 * and after (see memoria.c).  One doubling is available: 32 -> 64.
 */
mem_u32 mem_hid(void);
mem_u32 mem_hid_max(void);
int mem_widen_hidden(void);  /* new hidden width, or -1 at the ceiling */

/*
 * Checkpoints carry the weights, not the living concentrations: a snapshot is
 * a point in weight space a caller can return to after a bad lesson.  The
 * blob is self describing (magic, version, size, crc) so a stale or torn copy
 * is rejected instead of silently loaded.  Version 2 includes the unit count
 * and the grown units, so a snapshot taken before a growth is rejected by the
 * byte check rather than being half loaded; carry priors forward across growth
 * by growing first and restoring a v2 snapshot afterwards.  Version 4 adds the
 * prediction head, so what the head learned from experience travels with the
 * weights it was learned against.
 */
#define MEM_CKPT_MAGIC 0x4B50434Du   /* "MCPK" */
#define MEM_CKPT_VERSION 4u

struct mem_ckpt_head {
    mem_u32 magic;
    mem_u32 version;
    mem_u32 bytes;      /* sizeof(struct mem_weights) at save time */
    mem_u32 dim;
    mem_u32 steps;      /* core step count when saved */
    mem_u32 crc;        /* over the weight bytes that follow */
};

/* Whole blob size: header + weights. */
#define MEM_CKPT_BYTES ((mem_u32)(sizeof(struct mem_ckpt_head) + \
                                  sizeof(struct mem_weights)))

mem_u32 mem_checkpoint_bytes(void);

/* Write a checkpoint into dst (at least mem_checkpoint_bytes()); returns the
 * size written, or 0 if the buffer is too small. */
mem_u32 mem_checkpoint(void *dst, mem_u32 cap);

/* Load a checkpoint; returns 0, or -1 on size/magic/version/crc mismatch. */
int mem_restore(const void *src, mem_u32 len);

mem_u32 mem_crc32(const void *buf, mem_u32 len);

#endif
