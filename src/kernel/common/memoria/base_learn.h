#ifndef MEM_LEARN_H
#define MEM_LEARN_H

#include "base_types.h"

/*
 * 学习参数：一处定义，核与技能头共用。
 *
 * 以前这些数是两份 #define：memoria.c 一套（习惯化、读出头 Hebb、回拉、
 * 迹），act.c 又一套（策略、价值、门控、成熟度）。两套各自活在自己的
 * 文件里，谁也改不了对方，落盘也各自一格，于是"一个行为模型"在参数上
 * 是散的。
 *
 * 现在它们是一个结构体的字段：
 *   - 默认值就是各处的原值，文件里没有这一段时行为逐位不变；
 *   - 整段写进主件，跟权重一起走，不再靠谁在外面补一刀；
 *   - 训练改一个数，核和头同时生效。
 *
 * 字段一律 32 位无符号（值域都在这之内，且没有负数）。用时由调用方
 * 决定按 mem_fx（Q16.16）还是按整数解释，宏里已经各自带好转换。
 */
struct mem_learn {
    /* 核：习惯化 */
    mem_u32 adapt_rate;      /* 6554   0.1/拍 */
    mem_u32 adapt_gain;      /* 32768  0.5 */
    /* 核：读出头 Hebb */
    mem_u32 hebb_lr;         /* 16     1/4096 */
    mem_u32 hebb_gate;       /* 1311   0.02：novelty 低于它不学 */
    mem_u32 hebb_cap;        /* 262144 4.0 */
    /* 核：回拉与迹 */
    mem_u32 pull_every;      /* 64     多少拍回拉一次 */
    mem_u32 pull_step;       /* 2048   1/32 */
    mem_u32 trace_decay;     /* 61604  0.94 */
    mem_u32 trace_lr;        /* 164    1/400 */
    /* 技能头：策略、探索、裁剪 */
    mem_u32 act_lr;          /* 1966   3/100 */
    mem_u32 act_lr_horizon;  /* 3000   lr = lr/(1+t/H) */
    mem_u32 act_noise;       /* 6554   0.10 */
    mem_u32 act_cap;         /* 131072 2.0 */
    mem_u32 act_trace_decay; /* 58982  0.90 */
    mem_u32 act_gamma;       /* 58982  0.90 */
    mem_u32 act_trace_cap;   /* 196608 3.0 */
    /* 技能头：价值头 */
    mem_u32 act_vlr;         /* 3277   0.05 */
    mem_u32 act_vcap;        /* 262144 4.0 */
    /* 技能头：门控 */
    mem_u32 act_gate_lr;     /* 983    0.015 */
    mem_u32 act_gate_neg;    /* 32768  落选者半价 */
    /* 技能头：成熟度 */
    mem_u32 act_meta_cap;    /* 160    最硬留三成 */
    mem_u32 act_meta_floor;  /* 32     最软也给一点 */
    mem_u32 act_meta_up;     /* 1 */
    mem_u32 act_meta_down;   /* 1 */
    mem_u32 act_meta_event;  /* 8192   0.125：|adv| 够大才算有事 */
    mem_u32 act_meta_trace;  /* 8192   0.125：真被推过才记账 */
    /* 语言：学习率与退火。以前这两个数写死在 train.cu，语言训练看不到
     * 权重是什么状态；现在它们跟权重一起走。 */
    mem_u32 lang_lr;         /* 2048   基准学习率 */
    mem_u32 lang_lr_horizon; /* 40000  lr = lr/(1+step/H) */
    /* 环：账与采样。这几份原来散在 diff_result.c 与 ring_core.c 的常量里，
     * 一个模型一份配置，不该有第二处。 */
    mem_u32 ring_rwd_gain;   /* 16384  0.25：到点、进休息各记这一份 */
    mem_u32 ring_hit_gain;   /* 65536  1.0：撞的罚，用时取负 */
    mem_u32 ring_pulse;      /* 30     有结果后余味多少拍 */
    mem_u32 lang_temp;       /* 65536  1.0：采样温度 */
    mem_u32 lang_topk;       /* 0      0 = 全取 */
};

/* 段头 magic：'L' 'P' 'R' 'M'，与主件各段同一套规则。 */
#define MEM_LEARN_MAGIC 0x4D52504Cu

/* 单例。整个进程只有这一份；训练改它，核和头同时看见。 */
extern struct mem_learn mem_lr;

/* 把 p 填成各处的原值。 */
void mem_learn_default(struct mem_learn *p);

/* 落盘段：8 字节头（magic + 自述长度）+ 结构体。 */
mem_u32 mem_learn_bytes(void);
mem_u32 mem_learn_write(void *dst, const struct mem_learn *p);
int mem_learn_read(struct mem_learn *p, const void *src, mem_u32 len);

#endif
