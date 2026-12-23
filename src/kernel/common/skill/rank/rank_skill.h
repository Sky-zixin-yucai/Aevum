#ifndef AEVUM_COMMON_SKILL_RANK_SKILL_H
#define AEVUM_COMMON_SKILL_RANK_SKILL_H

#include "../../memoria/ring.h"

/*
 * 排序技能。
 *
 * 这个模块不产生判断，它只负责把"一条候选"翻译成核能看的东西，再把核的
 * 读出量翻译回一串可以排序的数。判断本身在核里，模块里没有阈值、没有打分
 * 公式、没有 if 分支决定谁该死在前头——一旦这里有了，核就退化成装饰。
 *
 * 技能的三个要素，缺一个就只是函数调用：
 *   输入：七个特征，主机按自己的口径填（Q16.16，0..1）
 *   动作：塞进 ch[2..8]，走一步核，回十三样读出量
 *   成败：reward/punish 落到 ch[11] 的偏置脉冲，可塑性才有方向
 *
 * 为什么特征不塞 ch[0]/ch[1]：那两格是核自己的时间感（uptime 锯齿、
 * cadence 抖动），抢了它们等于把核的表弄坏。ch[2..8] 是固件注释里
 * 明写留给"具体机器自己的量"的位置。
 *
 * 为什么奖惩要过一手 credit 闩：reward 到账到下一拍之间，10Hz 的 tick
 * 会把 pending 清掉，奖惩就永远教不到打分这一步。闩由 rank 取走，取一次
 * 清一次，tick 那边不受影响。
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

struct rank_skill {
    mem_fx feat[RANK_FEATURES];
    unsigned int n;   /* 这一条填了几格；0 表示没有候选 */
    int credit;       /* +1 奖 / -1 罚 / 0 无 */
};

void rank_skill_init(struct rank_skill *s);

/* 按序号写一格特征；越界忽略。写过几格就记几格。 */
void rank_skill_set(struct rank_skill *s, unsigned int idx, mem_fx value);

/* 记一次奖惩。只记一次，下一次打分用掉就清。 */
void rank_skill_credit(struct rank_skill *s, int sign);

/* 当前这一拍该给 ch[11] 什么值。 */
mem_fx rank_skill_bias(const struct rank_skill *s);

/* 清空 ch[]，把特征摆到 ch[RANK_CH_BASE..] 与偏置口上。 */
void rank_skill_fill_input(const struct rank_skill *s, mem_fx ch[], unsigned int nch);

/* 取走这一拍的奖惩（消耗品）。 */
void rank_skill_consume_credit(struct rank_skill *s);

/* 把一步读出的 rep 摊成 RANK_OUT 个数，返回摊了几格。 */
unsigned int rank_skill_read(const struct mem_report *rep, mem_fx out[RANK_OUT]);

#endif
