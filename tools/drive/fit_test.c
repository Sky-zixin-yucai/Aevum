/*
 * 抽象数据的最小拟合测试：不需要车、不需要场景、不需要文本。
 * 输入 17 维随机向量，目标是它过一遍固定的 4×17 矩阵、落进 ±1 范围内的
 * 四个数。训练就是 act_step 加 act_set_target。
 *
 * 用法：fit_test [基数量] [非线性 0/1] [批量]
 *   基数量 0 = 允许自动生长；n = 固定 n 个
 *   批量 1 = 每拍更新（原样）；16 = 攒 16 拍平均后推一次
 * 输出 CSV：step,train,test,units
 */
#include <stdio.h>
#include <stdlib.h>

#include "apply_act.h"

static unsigned int s = 12345u;

static int rnd(void)
{
    s = s * 1103515245u + 12345u;
    return (int)((s >> 16) & 0x7fffu) - 16384;
}

static long clamp1(long v)
{
    if (v > 65536)
        return 65536;
    if (v < -65536)
        return -65536;
    return v;
}

static void make_tgt(const mem_fx *x, const mem_fx w[8][ACT_IN],
                     mem_fx *t, unsigned dim, int nonlin)
{
    unsigned int i;
    unsigned int j;

    for (i = 0; i < dim; i++) {
        long v = 0;

        for (j = 0; j < ACT_IN; j++)
            v += (long)w[i][j] * (long)x[j] / 65536;
        v = clamp1(v);
        if (nonlin) {
            /* 纯二次：线性头结构上拟合不了，只有弯折那层能接。 */
            v = clamp1(v * (v < 0 ? -v : v) / 65536);
        }
        t[i] = (mem_fx)v;
    }
}

int main(int argc, char **argv)
{
    static mem_fx x[ACT_IN];
    static mem_fx tgt[8];
    static mem_fx w[8][ACT_IN];
    static mem_fx xt[16][ACT_IN];
    static mem_fx yt[16][8];
    unsigned int q;
    unsigned int dim = 4u;
    unsigned int units = argc > 1 ? (unsigned int)atoi(argv[1]) : 0u;
    int nonlin = argc > 2 ? atoi(argv[2]) : 0;
    unsigned int batch = argc > 3 ? (unsigned int)atoi(argv[3]) : 1u;
    unsigned int i;
    unsigned int j;
    unsigned int t;

    act_init();
    if (!act_set_width(dim))
        return 1;
    act_set_units(units);
    act_set_ugrow(units == 0u);
    act_set_batch(batch);
    for (i = 0; i < dim; i++)
        for (j = 0; j < ACT_IN; j++)
            w[i][j] = (mem_fx)(rnd() * 2);
    /* 固定测试集：每次都拿同样 16 条来量，看的才是拟合而不是单点噪声。 */
    for (q = 0; q < 16u; q++) {
        for (j = 0; j < ACT_IN; j++)
            xt[q][j] = (mem_fx)rnd();
        make_tgt(xt[q], w, yt[q], dim, nonlin);
    }
    printf("step,train,test,units\n");

    for (t = 0; t < 40000u; t++) {
        struct act_out out;
        const mem_fx *y;
        long e = 0;

        for (j = 0; j < ACT_IN; j++)
            x[j] = (mem_fx)rnd();
        make_tgt(x, w, tgt, dim, nonlin);
        act_set_target(tgt, dim);
        act_step(x, &out);
        y = act_out_vec();
        for (i = 0; i < dim; i++) {
            long d = (long)tgt[i] - (long)y[i];

            e += d < 0 ? -d : d;
        }
        if (t % 2000u == 1999u) {
            long te = 0;

            for (q = 0; q < 16u; q++) {
                const mem_fx *yv;

                act_clear_target();
                act_step(xt[q], &out);
                yv = act_out_vec();
                for (i = 0; i < dim; i++) {
                    long d = (long)yt[q][i] - (long)yv[i];

                    te += d < 0 ? -d : d;
                }
            }
            printf("%u,%ld,%ld,%u\n", t + 1u, e, te / 16, act_units());
        }
    }
    return 0;
}
