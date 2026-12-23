/*
 * 排序技能：主机摆特征，核出反应，u 决定怎么读，奖惩改 u。
 *
 * 这个文件里的每一个数都能被真机上的行为否证：u 会随着奖惩变，score 会跟着
 * 变，排在前面的候选会换人。改不动就说明这套读法在这里不成立，不许用"再做
 * 一版"糊过去。
 */

#include "rank_skill.h"

static mem_fx half_centred(mem_fx v)
{
    /* v - 0.5，再右移一位防止后面相乘溢出（Q16 乘积上限 2^31）。 */
    return (v - (MEM_FX_ONE / 2)) / 2;
}

void rank_skill_init(struct rank_skill *s)
{
    unsigned int i;

    for (i = 0u; i < RANK_FEATURES; i++)
        s->feat[i] = 0;
    s->n = 0u;

    for (i = 0u; i < RANK_OUT; i++) {
        s->out[i] = 0;
        s->w[i] = 0;
    }
    s->out_n = 0u;

    s->credit = 0;
    s->scored = 0u;
    s->rewarded = 0u;
    s->punished = 0u;
}

void rank_skill_set(struct rank_skill *s, unsigned int idx, mem_fx value)
{
    if (idx >= RANK_FEATURES)
        return;
    s->feat[idx] = value;
    if (idx + 1u > s->n)
        s->n = idx + 1u;
}

void rank_skill_clear_feat(struct rank_skill *s)
{
    unsigned int i;

    for (i = 0u; i < RANK_FEATURES; i++)
        s->feat[i] = 0;
    s->n = 0u;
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

mem_fx rank_skill_run(struct rank_skill *s)
{
    unsigned int i;
    mem_fx score = 0;

    /* 输入：清干净，摆特征，偏置口给余味。ch0/ch1 留给核的时间感。 */
    for (i = 0u; i < MEM_IN_EXT; i++)
        s->in.ch[i] = 0;
    for (i = 0u; i < RANK_FEATURES && i < s->n; i++)
        s->in.ch[RANK_CH_BASE + i] = s->feat[i];
    s->in.ch[RANK_CH_BIAS] = rank_skill_bias(s);

    mem_step(&s->in, &s->rep);
    s->credit = 0;   /* 余味已经喂进这一拍 */

    for (i = 0u; i < MEM_DRIVES; i++)
        s->out[i] = s->rep.drives[i];
    s->out[MEM_DRIVES] = s->rep.density;
    for (i = 0u; i < MEM_DEPTHS; i++)
        s->out[MEM_DRIVES + 1u + i] = s->rep.energy[i];
    s->out[MEM_DRIVES + 1u + MEM_DEPTHS] = s->rep.q_mean;
    s->out_n = MEM_DRIVES + 4u;

    /*
     * 读一个数出来：Σ w_k · (r_k - 0.5)。
     * u 全 0 时所有候选同分，这是诚实起点——还没学过，就没有偏好。
     * 两次折半是为了让 Q16 的乘积留在 32 位里（S31 没有 64 位乘）。
     */
    for (i = 0u; i < s->out_n; i++)
        score += (s->w[i] * half_centred(s->out[i])) / (MEM_FX_ONE / 2);

    s->scored++;
    return score;
}

void rank_skill_learn(struct rank_skill *s, int y)
{
    unsigned int i;
    mem_fx sign;

    if (s->out_n == 0u)
        return;
    if (y > 0) {
        sign = MEM_FX_ONE;
        s->rewarded++;
    } else if (y < 0) {
        sign = -MEM_FX_ONE;
        s->punished++;
    } else {
        return;
    }

    /*
     * 感知机式更新：真值把它按下去的那些维抬起来，非真值把抬它的那些维压下去。
     * 中心化 0.5 之后，驱动高的维在"真值"时被加分、在"噪音"时被减分，方向由
     * 奖惩决定——这正是小车那套里 reward 干的事。
     */
    for (i = 0u; i < s->out_n; i++) {
        mem_fx step = (sign * half_centred(s->out[i])) / MEM_FX_ONE;

        s->w[i] += step / 32;   /* 1/32 再乘半个单位 == 1/64 的学习率 */
        if (s->w[i] > RANK_W_LIMIT)
            s->w[i] = RANK_W_LIMIT;
        if (s->w[i] < -RANK_W_LIMIT)
            s->w[i] = -RANK_W_LIMIT;
    }
}

unsigned int rank_skill_out(const struct rank_skill *s, mem_fx dst[RANK_OUT])
{
    unsigned int i;

    for (i = 0u; i < s->out_n; i++)
        dst[i] = s->out[i];
    return s->out_n;
}

mem_fx rank_skill_weight(const struct rank_skill *s, unsigned int k)
{
    if (k >= RANK_OUT)
        return 0;
    return s->w[k];
}
