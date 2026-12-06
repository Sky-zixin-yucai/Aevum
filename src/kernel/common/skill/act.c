#include "act.h"

#include "mem_math.h"
#include "mem_types.h"

/*
 * 初值不是零。零输出等于停着不动，车永远拿不到第一次奖励，学习就无从开始。
 * 这里给的是一个粗解：油门随前方净空减小而减小，方向朝目标方位打。
 * 学习要做的是把这个粗解改好，而不是从一片空白里赌出来。
 */
#define ACT_LR 655        /* 1/100：二十个参数，比 out_w 可以快得多 */
#define ACT_NOISE 6554    /* 0.10：加了才探索得到，太大车会抖 */
#define ACT_CAP 131072    /* ±2.0：留出翻转余地，不许吃满 */

static mem_fx act_weight[ACT_OUT][ACT_IN] = {
    /*
     * throttle 看两路：正前净空给前进，目标方位余弦给倒档。feat[1] = cos(rel)，
     * 目标在正后方时是 -1，这一项让"倒车"从第一拍就是一个可用技能，而不是
     * 等 REINFORCE 从零学。退多少、退不退，仍由这一层自己调。
     * steer: 朝目标打，最近那棵树在哪边就往另一边让。
     */
    { 0, -16384, 0, 0, 39322, 0, 0, 0, 0, 0, 0 },
    { 49152, 0, 0, 0, 0, 0, 0, 0, 0, -22938, 0 }
};
static mem_fx act_bias[ACT_OUT];

static mem_fx last_feat[ACT_IN];
static mem_fx last_eps[ACT_OUT];
static mem_u32 act_ready;
static mem_u32 act_count;
static mem_u32 act_seed = 20261206u;

static mem_u32 act_rand(void)
{
    act_seed = act_seed * 1103515245u + 12345u;
    return (act_seed >> 16) & 0x7fffu;
}

/* 一拍探索噪声，±ACT_NOISE，中心为零。 */
static mem_fx act_noise(void)
{
    mem_i32 k = (mem_i32)(act_rand() % 2001u) - 1000;

    return (mem_fx)(k * ACT_NOISE / 1000);
}

static mem_fx act_clamp1(mem_i64 v)
{
    if (v > 65536)
        return 65536;
    if (v < -65536)
        return -65536;
    return (mem_fx)v;
}

void act_init(void)
{
    unsigned int i;

    for (i = 0; i < ACT_OUT; i++)
        act_bias[i] = 0;
    act_ready = 0;
    act_count = 0;
    /* seed 不在这里重置：命令行可能在 init 前后设，重置会把它吃掉。 */
}

void act_step(const mem_fx feat[ACT_IN], struct act_out *out)
{
    unsigned int i;
    unsigned int j;
    mem_fx y[ACT_OUT];

    for (i = 0; i < ACT_OUT; i++) {
        mem_i64 s = act_bias[i];

        for (j = 0; j < ACT_IN; j++)
            s += (mem_i64)act_weight[i][j] * (mem_i64)feat[j] / 65536;
        last_eps[i] = act_noise();
        y[i] = act_clamp1(s + (mem_i64)last_eps[i]);
    }
    for (j = 0; j < ACT_IN; j++)
        last_feat[j] = feat[j];
    act_ready = 1;

    out->throttle = y[0];
    out->steer = y[1];
}

void act_credit(mem_fx reward)
{
    unsigned int i;
    unsigned int j;
    mem_i64 r;

    if (!act_ready)
        return;
    act_ready = 0;
    if (reward == 0)
        return;
    r = reward;
    if (r > 32768)
        r = 32768;
    else if (r < -32768)
        r = -32768;
    for (i = 0; i < ACT_OUT; i++) {
        for (j = 0; j < ACT_IN; j++) {
            mem_i64 dw = r * (mem_i64)last_eps[i] / 65536;

            dw = dw * (mem_i64)last_feat[j] / 65536;
            dw = dw * ACT_LR / 65536;
            if (dw == 0)
                continue;
            act_weight[i][j] += (mem_fx)dw;
            if (act_weight[i][j] > ACT_CAP)
                act_weight[i][j] = ACT_CAP;
            else if (act_weight[i][j] < -ACT_CAP)
                act_weight[i][j] = -ACT_CAP;
        }
    }
    act_count++;
}

mem_u32 act_steps(void)
{
    return act_count;
}

mem_fx *act_w(void)
{
    return &act_weight[0][0];
}

mem_fx *act_b(void)
{
    return act_bias;
}

mem_fx act_noise_level(void)
{
    return ACT_NOISE;
}

/* 诊断用：换一条探索噪声序列。单次跑分不清是效果还是运气，靠它做多种子对照。 */
void act_seed_set(mem_u32 s)
{
    act_seed = s ? s : 1u;
}
