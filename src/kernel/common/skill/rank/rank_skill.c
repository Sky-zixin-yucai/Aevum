/*
 * 排序技能：主机摆特征、核给判断、主机按真值结算。
 *
 * 这里没有任何排序逻辑。要看一个候选值不值得先看，只有核知道，而它知道
 * 的方式是权重——权重由可塑性在奖惩下自己动，不在这个文件里。
 */

#include "rank_skill.h"

void rank_skill_init(struct rank_skill *s)
{
    unsigned int i;

    for (i = 0u; i < RANK_FEATURES; i++)
        s->feat[i] = 0;
    s->n = 0u;
    s->credit = 0;
}

void rank_skill_set(struct rank_skill *s, unsigned int idx, mem_fx value)
{
    if (idx >= RANK_FEATURES)
        return;
    s->feat[idx] = value;
    if (idx + 1u > s->n)
        s->n = idx + 1u;
}

void rank_skill_credit(struct rank_skill *s, int sign)
{
    if (sign > 0)
        s->credit = 1;
    else if (sign < 0)
        s->credit = -1;
    else
        s->credit = 0;
}

mem_fx rank_skill_bias(const struct rank_skill *s)
{
    if (s->credit > 0)
        return MEM_FX_ONE + RANK_CREDIT_STEP;
    if (s->credit < 0)
        return MEM_FX_ONE - RANK_CREDIT_STEP;
    return MEM_FX_ONE;
}

void rank_skill_fill_input(const struct rank_skill *s, mem_fx ch[], unsigned int nch)
{
    unsigned int i;

    for (i = 0u; i < nch; i++)
        ch[i] = 0;

    /* 时间感那两格留给核自己：这里不碰 ch0/ch1。 */
    for (i = 0u; i < RANK_FEATURES && i < s->n; i++) {
        if (RANK_CH_BASE + i < nch)
            ch[RANK_CH_BASE + i] = s->feat[i];
    }

    if (RANK_CH_BIAS < nch)
        ch[RANK_CH_BIAS] = rank_skill_bias(s);
}

void rank_skill_consume_credit(struct rank_skill *s)
{
    s->credit = 0;
}

unsigned int rank_skill_read(const struct mem_report *rep, mem_fx out[RANK_OUT])
{
    unsigned int i;
    unsigned int k = 0u;

    for (i = 0u; i < MEM_DRIVES && k < RANK_OUT; i++)
        out[k++] = rep->drives[i];
    if (k < RANK_OUT)
        out[k++] = rep->density;
    for (i = 0u; i < MEM_DEPTHS && k < RANK_OUT; i++)
        out[k++] = rep->energy[i];
    if (k < RANK_OUT)
        out[k++] = rep->q_mean;
    return k;
}
