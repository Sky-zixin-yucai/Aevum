#ifndef AEVUM_COMMON_SKILL_RANK_SKILL_H
#define AEVUM_COMMON_SKILL_RANK_SKILL_H

#include "../../memoria/ring.h"

/*
 * 排序技能（含训练策略）。
 *
 * 这个模块既不含阈值也不含"哪个特征更重要"：判断的标准是一条权重向量 u，
 * 它长在核的读出量上（十三维：8 驱动 + 分支密度 + 3 层能量 + q 均值）。
 * 也就是说，技能看见的不是漏洞库的字段，而是核对"这条候选"的反应；u 只决定
 * 该怎么读这个反应。u 由奖惩在线改，改的规则也在这个文件里——训练策略属于
 * 技能，不属于内核。
 *
 * 为什么长在读出上而不是直接长在七个特征上：小车那套之所以有效，是因为权重
 * 接在有世界坐标、有避障、有奖惩的身体上。这里对应"身体"的就是核的读出——
 * 特征只负责刺激它，判断发生在它里面。直接对特征做线性回归，核就成了摆设，
 * 那正是之前被否掉的做法。
 *
 * 学习规则（Q16.16 定点，一步一改，不需要历史样本）：
 *   y = +1（这条是真值）/ -1（这条不是）
 *   u_k += lr * y * (r_k - 0.5)
 * 减去 0.5 是因为驱动挤在高位，不中心化的话第一次更新就会把所有权重推同向。
 * lr = 1/64，与内核既有 MEM_PRED_LR 同一个量级。
 */

/* 特征个数：版本对上、证据等级、CVSS、KEV、公开利用、库内条数、命中密度。 */
#define RANK_FEATURES 7

/* 输入通道起点：ch2。ch0/ch1 是核的时间感，不许动。 */
#define RANK_CH_BASE 2u

/* 奖惩偏置口：与 main.c 里 tick 的口径同一个数（1.5 / 0.5 → ±0.5）。 */
#define RANK_CH_BIAS 11u
#define RANK_CREDIT_STEP ((mem_fx)32768)

/* 读出量：8 驱动 + 分支密度 + 3 层能量 + q 均值。 */
#define RANK_OUT 13

/* 学习率（1/64 的等效口径）与权重上限：单维不超过 ±1（Q16.16）。 */
#define RANK_LR ((mem_fx)1024)
#define RANK_W_LIMIT MEM_FX_ONE

struct rank_skill {
    mem_fx feat[RANK_FEATURES];
    unsigned int n;          /* 这一条填了几格；0 表示没有候选 */

    mem_fx out[RANK_OUT];    /* 上一条候选的核读出，学习要用 */
    unsigned int out_n;

    mem_fx w[RANK_OUT];      /* 训练出来的读法 */
    int credit;              /* +1 奖 / -1 罚 / 0 无（核的余味） */

    mem_u32 scored;          /* 打过分几条 */
    mem_u32 rewarded;
    mem_u32 punished;

    struct mem_input in;     /* 技能自己持有的核入口，内核不必知道 */
    struct mem_report rep;
};

void rank_skill_init(struct rank_skill *s);

/* 按序号写一格特征；越界忽略。 */
void rank_skill_set(struct rank_skill *s, unsigned int idx, mem_fx value);

/*
 * 清掉上一条候选的特征（不清权重）。
 * 权重是学出来的资产，只该由 wzero 或 rank_skill_init 清；换一条候选就清，
 * 等于每学一次忘一次——这一条单拎出来是因为它踩过。
 */
void rank_skill_clear_feat(struct rank_skill *s);

/* 奖惩闩：下一次打分时给核 ch[11] 一个脉冲（余味），核那边的可塑性照旧。 */
void rank_skill_credit(struct rank_skill *s, int sign);

/* 当前这一拍该给 ch[11] 什么值。 */
mem_fx rank_skill_bias(const struct rank_skill *s);

/*
 * 打分：把特征摆到核入口，走一步，摊出十三维，再按 u 读成一个数。
 * 返回 Q16.16 的分数（0..1 之间夹住），核读出同时留在 s->out。
 */
mem_fx rank_skill_run(struct rank_skill *s);

/* 训练：y>0 表示"这条是真值"，y<0 表示"这条不是"。用上一条候选的读出改 u。 */
void rank_skill_learn(struct rank_skill *s, int y);

/* 把上一条候选的读出摊出来（给上层打印用），返回摊了几格。 */
unsigned int rank_skill_out(const struct rank_skill *s, mem_fx dst[RANK_OUT]);

/* 权重视图（给上层打印用），越界返回 0。 */
mem_fx rank_skill_weight(const struct rank_skill *s, unsigned int k);

#endif
