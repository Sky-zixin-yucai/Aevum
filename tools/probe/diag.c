/*
 * 网络能不能学：在训练集自己身上测。
 *
 * 不看留出，只看"同一批训练样本，一万步之后损失降没降"。
 * 连训练集都压不下去，说明这套定点反向传播本身没把信号送进去，
 * 跟目标函数、跟蒸馏、跟上下文长度都无关。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include "lang.h"

#define Q20D 1048576.0

static unsigned short *g_ids;
static size_t g_n;
static unsigned int g_V = 2048;
static unsigned int g_rng = 2463534242u;

static unsigned int rnd_next(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

static int load_ids(const char *path)
{
    FILE *f = fopen(path, "rb");
    long sz;

    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    g_n = (size_t)sz / sizeof(unsigned short);
    g_ids = (unsigned short *)malloc((size_t)sz);
    if (!g_ids || fread(g_ids, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        return 0;
    }
    fclose(f);
    return 1;
}

/* 固定一批点，逐千步测同一个量，曲线才有可比性。 */
static double eval_fixed(const size_t *pts, int n)
{
    unsigned short ctx[BP_CTX];
    double sum = 0.0;
    int k;

    for (k = 0; k < n; k++) {
        const mem_fx *sc;
        unsigned int tgt = g_ids[pts[k]];
        double mx;
        double acc = 0.0;
        unsigned int i;

        for (i = 0; i < (unsigned int)BP_CTX; i++)
            ctx[i] = g_ids[pts[k] - BP_CTX + i];
        sc = bp_forward(ctx);
        mx = sc[0] / Q20D;
        for (i = 1; i < (unsigned int)BP_OUT; i++) {
            double v = sc[i] / Q20D;

            if (v > mx)
                mx = v;
        }
        for (i = 0; i < (unsigned int)BP_OUT; i++)
            acc += exp(sc[i] / Q20D - mx);
        if (tgt >= (unsigned int)BP_OUT)
            tgt = (unsigned int)BP_UNK;
        sum -= log(exp(sc[tgt] / Q20D - mx) / acc);
    }
    return n ? sum / (double)n : 0.0;
}

int main(int argc, char **argv)
{
    const char *ids = NULL;
    unsigned int steps = 10000;
    unsigned int every = 1000;
    unsigned int npts = 1000;
    unsigned int lr = 0;
    unsigned int batch = 1;
    size_t use = 2000000;
    size_t *pts;
    unsigned short ctx[BP_CTX];
    unsigned int i;
    unsigned int s;
    int a;

    for (a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "--ids") && a + 1 < argc)
            ids = argv[++a];
        else if (!strcmp(argv[a], "--steps") && a + 1 < argc)
            steps = (unsigned int)atoi(argv[++a]);
        else if (!strcmp(argv[a], "--lr") && a + 1 < argc)
            lr = (unsigned int)atoi(argv[++a]);
        else if (!strcmp(argv[a], "--batch") && a + 1 < argc)
            batch = (unsigned int)atoi(argv[++a]);
        else if (!strcmp(argv[a], "--use") && a + 1 < argc)
            use = (size_t)strtoull(argv[++a], NULL, 10);
    }
    if (!ids || !load_ids(ids)) {
        fprintf(stderr, "need --ids\n");
        return 1;
    }
    if (use > g_n)
        use = g_n;

    g_V = 2048;
    for (i = 0; i < use; i++)
        if (g_ids[i] >= g_V)
            g_V = (unsigned int)g_ids[i] + 1;

    pts = (size_t *)malloc((size_t)npts * sizeof(size_t));
    if (!pts)
        return 1;
    for (i = 0; i < npts; i++)
        pts[i] = BP_CTX + 1 + (size_t)(rnd_next() % (unsigned int)(use - BP_CTX - 2));

    bp_init();
    if (lr)
        bp_set_lrfix((mem_fx)lr);
    if (batch > 1)
        bp_set_batch((int)batch);
    fprintf(stderr, "训练段 %zu 字，测试点 %u 个，步数 %u，批 %u\n", use, npts,
            steps, batch);
    fprintf(stderr, "步 0 训练集损失 %.3f\n", eval_fixed(pts, (int)npts));

    for (s = 1; s <= steps; s++) {
        size_t pos = BP_CTX + (size_t)(rnd_next() % (unsigned int)(use - BP_CTX - 1));

        for (i = 0; i < (unsigned int)BP_CTX; i++)
            ctx[i] = g_ids[pos - BP_CTX + i];
        bp_train(ctx, g_ids[pos]);
        if (s % every == 0)
            fprintf(stderr, "步 %u 训练集损失 %.3f\n", s, eval_fixed(pts, (int)npts));
    }
    if (steps % every)
        fprintf(stderr, "步 %u 训练集损失 %.3f\n", steps, eval_fixed(pts, (int)npts));
    return 0;
}
