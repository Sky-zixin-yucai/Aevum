#include "score_predict.h"

#include "project_math.h"

/*
 * 一步前瞻。每步的顺序是固定的：
 *   1. 用这一步的真值结算上一步的预测，得到误差；
 *   2. 若允许学，用这个误差和上一步的输入改权重（LMS）；
 *   3. 用这一步的输入给出下一步的预测。
 *
 * 之所以要延迟一步，是因为"下一步"在算它的时候还不存在。所有一步前瞻都
 * 是这个形状，误差因此天生带回授。
 *
 * 特征固定是"八个驱动 + 十六个通道 + 偏置"。第一版只喂驱动，energy 的误差
 * 一直不降——外部把驱动推上去那一段，光看驱动是看不见的。加上原始通道之后
 * 才有东西可学。
 */

static const unsigned int pred_target[MEM_PRED_TARGETS] = {
    MEM_DRIVE_ENERGY,
    MEM_DRIVE_CAUTION
};

static void build_x(mem_fx *x, const mem_fx ch[MEM_IN_EXT],
                    const mem_fx drives[MEM_DRIVES])
{
    unsigned int j;

    for (j = 0; j < MEM_DRIVES; j++)
        x[j] = drives[j];
    for (j = 0; j < MEM_IN_EXT; j++)
        x[MEM_DRIVES + j] = ch[j];
    x[MEM_PRED_IN - 1] = MEM_FX_ONE;   /* 偏置项，权重即偏置本身 */
}

void mem_predict_step(struct mem_predict *p, const mem_fx ch[MEM_IN_EXT],
                      const mem_fx drives[MEM_DRIVES], mem_u32 learn)
{
    mem_fx x[MEM_PRED_IN];
    unsigned int k;
    unsigned int j;

    if (p == 0 || ch == 0 || drives == 0)
        return;

    build_x(x, ch, drives);
    p->steps++;

    for (k = 0; k < MEM_PRED_TARGETS; k++) {
        unsigned int t = pred_target[k];
        mem_i64 acc = 0;
        mem_fx pred;

        if (p->primed) {
            mem_fx err = mem_sub(drives[t], p->pred[k]);

            p->err[k] = err;

            if (learn) {
                for (j = 0; j < MEM_PRED_IN; j++) {
                    mem_fx step = mem_mul(mem_mul(err, p->x_prev[j]),
                                          MEM_PRED_LR);

                    p->w[k][j] = mem_add(p->w[k][j], step);
                }
                p->trained++;
            }

            /* 评价信号：误差绝对值的滑动均值。它不关心世界好不好，只关心
             * 预判准不准，所以不需要外部奖励就能自己产生。 */
            p->gain[k] = mem_add(
                p->gain[k],
                mem_mul(mem_sub(mem_abs(err), p->gain[k]), MEM_PRED_ERR_RATE));
        }

        for (j = 0; j < MEM_PRED_IN; j++)
            acc += mem_mul64(p->w[k][j], x[j]);
        pred = (mem_fx)mem_sat(acc);
        p->pred[k] = mem_clamp(pred, 0, MEM_FX_ONE);
    }

    for (j = 0; j < MEM_PRED_IN; j++)
        p->x_prev[j] = x[j];
    p->primed = 1;
}

mem_fx mem_predict_value(unsigned int target)
{
    const struct mem_predict *p = mem_predict_get();

    return target < MEM_PRED_TARGETS ? p->pred[target] : 0;
}

mem_fx mem_predict_error(unsigned int target)
{
    const struct mem_predict *p = mem_predict_get();

    return target < MEM_PRED_TARGETS ? p->err[target] : 0;
}

mem_fx mem_predict_gain(unsigned int target)
{
    const struct mem_predict *p = mem_predict_get();

    return target < MEM_PRED_TARGETS ? p->gain[target] : 0;
}