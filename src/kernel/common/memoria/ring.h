#ifndef AEVUM_COMMON_MEMORIA_MEMORIA_H
#define AEVUM_COMMON_MEMORIA_MEMORIA_H

#include "base_types.h"
#include "base_weights.h"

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

/*
 * 把权重体接到调用方给的地址空间上。内核用它把 462 KiB 记忆体放进
 * 分片机的堆里，而不是内核 BSS；host 测试和旧链接方式不调用它，
 * 权重体继续落在静态区。arena 小于权重体时静默退回静态区。
 */
void mem_attach(void *arena, mem_u32 bytes);

void mem_init(void);
void mem_reset(void);
void mem_step(const struct mem_input *in, struct mem_report *out);
const struct mem_report *mem_last_report(void);
const char *mem_drive_name(unsigned int drive);

void mem_plasticity_set(mem_u32 on);
const struct mem_plasticity *mem_plasticity_get(void);
/*
 * 三因子学习走过的步数：奖励电平高过基线、并且真的按资格迹动过权重
 * 的次数。不落盘，只用来核对这条路径通没通。
 */
mem_u32 mem_credit_steps(void);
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
 * 一次遗忘回收：把重复造成的钝化清掉，适配层回到"第一次听见"的水平，
 * drift 重新量一遍。回收是生长的反面，由统一容量口在同一拍调用；
 * 核自己不定时清（每拍的 habituat 是连续的适应，不是回收）。
 */
void mem_forget_once(void);

/*
 * Checkpoints carry what the core has become and what it was in the middle of
 * thinking: weights, the adapters that made repetition cheap, the oscillator
 * phase, the slot stamps, the plasticity ledger and the working memory (q/k/v
 * of the last few beats) all travel together, so a restarted core resumes a
 * behaviour instead of a blank prior.  v4 carried only the weights and the
 * status index; v5 added the contents, which is what a restore reports as a
 * migration when it reads one.
 *
 * The blob is self describing (magic, version, size, per-section id and crc),
 * so a torn copy is refused instead of half loaded.  Versions older than the
 * current one are migrated, not refused: a new build reads the previous
 * layout and lifts it forward, which is how an upgrade keeps what the old
 * core learned.  Version 4 -> 5 is the first migration in the chain; it adds
 * the status and plasticity sections that v4 kept only in RAM.
 */
/*
 * 容器头：一份权重的家。
 *
 * 名字是 BPRT。旧格式（MCPK）那套容器已经整体换成这一个，两套不并存——
 * 这里只有一种头、一种读法。96 字节定长，后面跟段表；段的 id 与含义
 * 沿用它原来那一套：1 权重（核网 + 权重段）、2 状态、3 可塑性、4 词表、
 * 5 学习参数、6 思考环。
 *
 * 头里记形状与两段字节数，是为了让读的人不必先拆段就能认出这是一份
 * 什么权重的家；真正的边界仍以段表为准。
 */
#define MEM_CKPT_MAGIC 0x42505254u   /* "BPRT" */
#define MEM_CKPT_VERSION 2u

/* Section ids inside a payload. */
#define MEM_CKPT_SECTION_WEIGHTS 1u
#define MEM_CKPT_SECTION_STATUS  2u
#define MEM_CKPT_SECTION_PLASTIC 3u
#define MEM_CKPT_SECTION_LANG    4u   /* 词汇表：语言能力的器官数据，不含权重 */
#define MEM_CKPT_SECTION_LEARN   5u   /* 学习参数：核与技能头共用一份 */
#define MEM_CKPT_SECTION_THINK   6u   /* 无限思考环：子核、LAG 与读出（约 100 KB） */

struct mem_ckpt_head {
    mem_u32 magic;      /* "BPRT" */
    mem_u32 version;
    mem_u32 bytes;      /* 整个文件的字节数（含这个头） */
    mem_u32 crc;        /* over [头之后, bytes) */
    mem_u32 steps;      /* core step count when saved */
    mem_u32 flags;
    mem_u32 vocab;      /* 词表字节数 */
    mem_u32 emb;
    mem_u32 hid;
    mem_u32 layer;
    mem_u32 head;
    mem_u32 ctx;
    mem_u32 ff;
    mem_u32 tail;       /* 未用，恒 0 */
    mem_u32 ch;         /* 未用，恒 0 */
    mem_u32 wbytes;     /* 权重段字节数 */
    mem_u32 spk;        /* 未用，恒 0 */
    mem_u32 lrbase;     /* 未用，恒 0 */
    mem_u32 matbytes;   /* 成熟度段字节数 */
    mem_u32 segn;       /* 段表条数 */
    char    tag[16];    /* 谱系名 */
};

struct mem_ckpt_section {
    mem_u32 id;
    mem_u32 bytes;
};

/* 段 1 开头那个权重子块的定长头：magic / version / wbytes / lbytes。 */
#define MEM_CKPT_WBLK_HEAD 16u

/* What a checkpoint has to carry so the core wakes up where it stopped.  Fixed
 * layout: every field is a fixed-width core number, so the record is portable
 * between builds that share MEM_DIM.
 *
 * Working memory is in here on purpose.  energy and stamp say which slots hold
 * something; q/k/v are what they hold.  Carrying the index without the contents
 * would tell the core it remembers things it cannot read. */
struct mem_persist {
    mem_u32 steps;
    mem_fx osc_x;
    mem_fx osc_y;
    mem_fx q[MEM_DEPTHS][MEM_SLOTS][MEM_DIM];
    mem_fx k[MEM_DEPTHS][MEM_SLOTS][MEM_DIM];
    mem_fx v[MEM_DEPTHS][MEM_SLOTS][3][MEM_DIM];
    mem_fx energy[MEM_DEPTHS][MEM_SLOTS];
    mem_u32 stamp[MEM_DEPTHS][MEM_SLOTS];
    mem_fx adapt[MEM_DIM];
    mem_fx drives[MEM_DRIVES];
};

/* What a restore did: which version it read, how many migrations ran, and
 * whether the behaviour carried over or only the weights did. */
struct mem_restore_info {
    mem_u32 version_in;
    mem_u32 version_out;
    mem_u32 migrations;
    mem_u32 sections;
    mem_u32 carried_status;    /* 1: adapters and phase came back */
};

mem_u32 mem_checkpoint_bytes(void);

/* 段 4（词汇表）由宿主填：写快照前 set 上，读快照后 restored 取回。
   权重不在这里——核网与权重段都在段 1。 */
void mem_vocab_set(const void *p, mem_u32 n);
mem_u32 mem_vocab_size(void);
const void *mem_vocab_restored(mem_u32 *n);

/* Write a checkpoint into dst (at least mem_checkpoint_bytes()); returns the
 * size written, or 0 if the buffer is too small. */
mem_u32 mem_checkpoint(void *dst, mem_u32 cap);

/* Load a checkpoint; returns 0, or -1 on size/magic/crc mismatch.  Older
 * versions are migrated forward instead of refused. */
int mem_restore(const void *src, mem_u32 len);

/* What the last successful restore read and did. */
const struct mem_restore_info *mem_restore_last(void);

mem_u32 mem_crc32(const void *buf, mem_u32 len);

#endif
