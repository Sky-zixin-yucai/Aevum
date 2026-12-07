/*
 * 抽象数据的最小拟合测试：不需要车、不需要场景、不需要文本。
 * 输入是一条 17 维的随机向量，目标是它经过一个固定的 4×17 矩阵之后
 * 落在 ±1 范围内的四个数。训练就是 act_step 加 act_set_target——
 * 看误差能不能自己降下来。
 */
#include <stdio.h>
#include <stdlib.h>

#include "act.h"

static unsigned int s = 12345u;

static int rnd(void)
{
    s = s * 1103515245u + 12345u;
    return (int)((s >> 16) & 0x7fffu) - 16384;
}

int main(void)
{
    static mem_fx x[ACT_IN];
    static mem_fx tgt[8];
    static mem_fx w[8][ACT_IN];
    static mem_fx xt[16][ACT_IN];
    static mem_fx yt[16][8];
    unsigned int q;
    unsigned int dim = 4u;
    unsigned int i;
    unsigned int j;
    unsigned int t;
    long err0 = 0;
    long err1 = 0;

    act_init();
    if (!act_set_width(dim)) {
        printf("set_width failed\n");
        return 1;
    }
    for (i = 0; i < dim; i++)
        for (j = 0; j < ACT_IN; j++)
            w[i][j] = (mem_fx)(rnd() * 2);
    /* 固定测试集：每次都拿同样 16 条来量，才看得出拟合，而不是看单点噪声。 */
    for (q = 0; q < 16u; q++) {
        for (j = 0; j < ACT_IN; j++)
            xt[q][j] = (mem_fx)rnd();
        for (i = 0; i < dim; i++) {
            long v = 0;

            for (j = 0; j < ACT_IN; j++)
                v += (long)w[i][j] * (long)xt[q][j] / 65536;
            if (v > 65536)
                v = 65536;
            else if (v < -65536)
                v = -65536;
            yt[q][i] = (mem_fx)v;
        }
    }

    for (t = 0; t < 40000u; t++) {
        struct act_out out;
        const mem_fx *y;
        long e = 0;

        for (j = 0; j < ACT_IN; j++)
            x[j] = (mem_fx)rnd();
        for (i = 0; i < dim; i++) {
            long v = 0;

            for (j = 0; j < ACT_IN; j++)
                v += (long)w[i][j] * (long)x[j] / 65536;
            if (v > 65536)
                v = 65536;
            else if (v < -65536)
                v = -65536;
            tgt[i] = (mem_fx)v;
        }
        act_set_target(tgt, dim);
        act_step(x, &out);
        y = act_out_vec();
        for (i = 0; i < dim; i++) {
            long d = (long)tgt[i] - (long)y[i];

            e += d < 0 ? -d : d;
        }
        if (t == 99u)
            err0 = e;
        err1 = e;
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
            printf("step %6u  train %8ld  test %8ld\n", t + 1u, e, te / 16);
        }
    }
    printf("first100 %ld  last %ld  ratio %.3f\n",
           err0, err1, err0 ? (double)err1 / (double)err0 : 0.0);
    return 0;
}

