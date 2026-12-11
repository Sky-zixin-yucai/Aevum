#ifndef AEVUM_COMMON_MEMORIA_MEM_PREDICT_H
#define AEVUM_COMMON_MEMORIA_MEM_PREDICT_H

#include "base_types.h"
#include "base_weights.h"

/*
 * 预测头。
 *
 * 核现在会累、会坏、会习惯化，但它对自己下一步会怎样仍然只有"估计"，没有
 * "预期"。这两件事差一个误差信号，而误差信号正是可学习的东西：没有它，
 * 一个系统无论跑多久都只是在反应，不会因为预测错了而改。
 *
 * 这里只做最小的一件事——一步前瞻预测 energy 与 caution。输入不只是驱动，
 * 还有十六个原始通道：只看驱动等于只让自己猜自己，外部把驱动推上去的那一
 * 部分它永远看不见。误差写进 err，绝对值的滑动均值写进 gain。gain 就是后面
 * 评价信号的原型：它不关心世界好不好，只关心"我预判得准不准"，而这个量可以
 * 在没有任何外部奖励时自己产生。
 *
 * 冻结的核不学：learn 为 0 时只预测、不更新权重，这样宿主基线仍然逐位一致。
 */

/* 学习率 1/64。八个输入同向时的环路增益约 1/32，离发散还远。 */
#define MEM_PRED_LR ((mem_fx)1024)

/* 误差滑动平均的时间常数，1/16 每步。 */
#define MEM_PRED_ERR_RATE ((mem_fx)4096)

/* 一步。ch 是这一步的输入通道，drives 是这一步的真值，learn 非零才改权重。 */
void mem_predict_step(struct mem_predict *p, const mem_fx ch[MEM_IN_EXT],
                      const mem_fx drives[MEM_DRIVES], mem_u32 learn);

/* 只读视图；返回的值随每一步更新。 */
const struct mem_predict *mem_predict_get(void);

/* 两个目标各自的当前预测与误差，越界返回 0。 */
mem_fx mem_predict_value(unsigned int target);
mem_fx mem_predict_error(unsigned int target);
mem_fx mem_predict_gain(unsigned int target);

#endif
