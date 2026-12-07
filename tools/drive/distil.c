/*
 * 蒸馏验收：让网络去学三元表的形状，而不是学独热。
 *
 * 表这边已经知道"这几个字都接得上、那个更常见"，把整条分布当目标，
 * 每一步的坡度就密得多。网络是唯一输出，表只在训练时出现，两者不打架。
 *
 * 留出仍然按真实下一个字算交叉熵——老师和学生用的是同一把尺，
 * 不许拿表自己的分布给自己打分。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include "bp.h"
#include "tg.h"

/* Q20 定标，与 bp 内部一致。 */
#define Q20 1048576.0

static unsigned short *g_ids;
static size_t g_n;
static unsigned int g_V;
static unsigned int *g_bc;
static unsigned int *g_bt;
static tg *g_t;
static unsigned int g_rng = 123456789u;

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

/* 按表算这一步的目标分布：三元命中为主，逃逸部分交给二元。 */
static unsigned char g_seen[4096];

static void make_target(const unsigned short *ctx, double *tgt)
{
    unsigned int a = ctx[BP_CTX - 2];
    unsigned int b = ctx[BP_CTX - 1];
    unsigned int len = 0;
    const unsigned short *row = NULL;
    const unsigned int *rowb;
    unsigned int c;
    unsigned int j;
    unsigned int D = 0;
    double esc = 1.0;
    double base = 0.0;
    double bb;

    if (a < g_V && b < g_V)
        row = tg_row(g_t, a, b, &len);
    if (row && len) {
        for (j = 0; j < len; j++) {
            unsigned int x = row[j];

            if (x < g_V && !g_seen[x]) {
                g_seen[x] = 1;
                D++;
            }
        }
        for (j = 0; j < len; j++)
            if (row[j] < g_V)
                g_seen[row[j]] = 0;
        if (D) {
            esc = (double)D / ((double)len + (double)D);
            base = 1.0 - esc;
        }
    }
    if (b >= g_V) {
        for (c = 0; c < g_V; c++)
            tgt[c] = 1.0 / (double)g_V;
        return;
    }
    /*
     * 二元这一行归一化后正好为一，命中按 len 均摊后也为一，
     * 两者按 esc/base 相加就已经归一，不必再扫一遍求和。
     */
    rowb = g_bc + (size_t)b * g_V;
    bb = (double)g_bt[b] + 0.5 * (double)g_V;
    if (base > 0.0 && len) {
        double per = base / (double)len;

        for (c = 0; c < g_V; c++)
            tgt[c] = ((double)rowb[c] + 0.5) / bb * esc;
        for (j = 0; j < len; j++)
            if (row[j] < g_V)
                tgt[row[j]] += per;
    } else {
        for (c = 0; c < g_V; c++)
            tgt[c] = ((double)rowb[c] + 0.5) / bb;
    }
}

static double probe_loss(size_t skip, unsigned int nprobe)
{
    unsigned short ctx[BP_CTX];
    double sum = 0.0;
    unsigned int n = 0;
    size_t off = skip;

    while (n < nprobe && off + 1 < g_n) {
        unsigned int tgt = g_ids[off];
        const mem_fx *sc;
        double mx;
        double acc = 0.0;
        unsigned int i;

        if (tgt >= g_V) {
            off++;
            continue;
        }
        for (i = 0; i < (unsigned int)BP_CTX; i++)
            ctx[i] = g_ids[off - BP_CTX + i];
        sc = bp_forward(ctx);
        mx = sc[0] / Q20;
        for (i = 1; i < (unsigned int)BP_OUT; i++) {
            double v = sc[i] / Q20;

            if (v > mx)
                mx = v;
        }
        for (i = 0; i < (unsigned int)BP_OUT; i++)
            acc += exp(sc[i] / Q20 - mx);
        sum -= log(exp(sc[tgt] / Q20 - mx) / acc);
        off++;
        n++;
    }
    return n ? sum / (double)n : 0.0;
}

int main(int argc, char **argv)
{
    const char *ids = NULL;
    const char *model = NULL;
    size_t train = 40000000;
    size_t skip = 50000000;
    unsigned int probe = 200;
    unsigned int secs = 120;
    unsigned int steps = 0;
    double *tgt;
    unsigned short ctx[BP_CTX];
    time_t t0;
    unsigned int i;
    int a;
    double last = 0.0;

    for (a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "--ids") && a + 1 < argc)
            ids = argv[++a];
        else if (!strcmp(argv[a], "--model") && a + 1 < argc)
            model = argv[++a];
        else if (!strcmp(argv[a], "--train") && a + 1 < argc)
            train = (size_t)strtoull(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--skip") && a + 1 < argc)
            skip = (size_t)strtoull(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--probe") && a + 1 < argc)
            probe = (unsigned int)atoi(argv[++a]);
        else if (!strcmp(argv[a], "--secs") && a + 1 < argc)
            secs = (unsigned int)atoi(argv[++a]);
        else if (!strcmp(argv[a], "--batch") && a + 1 < argc)
            bp_set_batch(atoi(argv[++a]));
    }
    if (!ids || !load_ids(ids)) {
        fprintf(stderr, "need --ids\n");
        return 1;
    }
    if (train > g_n)
        train = g_n;

    g_V = 2048;
    for (i = 0; i < train; i++)
        if (g_ids[i] >= g_V)
            g_V = (unsigned int)g_ids[i] + 1;

    g_t = tg_new(g_V);
    if (!g_t || !tg_build(g_t, g_ids, train)) {
        fprintf(stderr, "tg build failed\n");
        return 1;
    }
    g_bc = (unsigned int *)calloc((size_t)g_V * g_V, sizeof(unsigned int));
    g_bt = (unsigned int *)calloc(g_V, sizeof(unsigned int));
    tgt = (double *)malloc((size_t)BP_OUT * sizeof(double));
    if (!g_bc || !g_bt || !tgt)
        return 1;
    for (i = 0; i + 1 < train; i++) {
        unsigned int x = g_ids[i];
        unsigned int y = g_ids[i + 1];

        if (x < g_V && y < g_V) {
            g_bc[(size_t)x * g_V + y]++;
            g_bt[x]++;
        }
    }

    bp_init();
    fprintf(stderr, "开始蒸馏，%u 秒上限\n", secs);
    t0 = time(NULL);
    while ((unsigned int)(time(NULL) - t0) < secs) {
        size_t pos = BP_CTX + (size_t)(rnd_next() % (unsigned int)(train - BP_CTX - 1));
        double l;

        for (i = 0; i < (unsigned int)BP_CTX; i++)
            ctx[i] = g_ids[pos - BP_CTX + i];
        make_target(ctx, tgt);
        l = bp_train_soft(ctx, tgt) / 1000.0;
        steps++;
        last = last * 0.999 + l * 0.001;
        if (steps % 40000 == 0) {
            double pp = probe_loss(skip, 60);

            fprintf(stderr, "步 %u 训练 %.3f 留出 %.3f\n", steps, last, pp);
        }
    }
    fprintf(stderr, "训练 %u 步，用时 %u 秒\n", steps, (unsigned int)(time(NULL) - t0));
    bp_set_noatt(0);
    if (probe) {
        double p = probe_loss(skip, probe);

        fprintf(stderr, "留出 %.3f nat（%u 条）\n", p, probe);
    }
    if (model) {
        FILE *fp;
        mem_u32 n = bp_size();
        unsigned char *buf = (unsigned char *)malloc(n);

        if (buf) {
            n = bp_get(buf, n);
            fp = fopen(model, "wb");
            if (fp) {
                fwrite(buf, 1, n, fp);
                fclose(fp);
                fprintf(stderr, "wrote: %s (%u bytes)\n", model, n);
            }
            free(buf);
        }
    }
    return 0;
}
