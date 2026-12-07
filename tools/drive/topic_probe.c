/*
 * 话题层验收：前面的字能不能给"这一段在讲什么"提供额外信息。
 *
 * 原语料是行格式，切 id 流的时候段落边界丢了，所以这里用定长窗口代替段落。
 * 窗口不聚类，改随机投影分桶：每个窗口取八次随机符号投影，拼成一个字节，
 * 落到 256 个桶之一。投影只看窗口内的字频，不看顺序，所以同一话题的窗口
 * 会落到同一桶，即使它们的具体字串完全不同。
 *
 * 话题只调制词频，不碰局部搭配：p = (1-w)*三元 + w*桶内字频。w 扫一遍。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "tg.h"

#define WIN 256
#define NB 256
#define NPROJ 8

static unsigned short *g_ids;
static size_t g_n;
static unsigned int g_V;
static unsigned int *g_bc;
static unsigned int *g_bt;
static unsigned char g_R[NPROJ][2048];
static unsigned int *g_tab;   /* [桶][字] */
static unsigned int *g_tt;    /* [桶] 总词数 */
static unsigned char g_seen[4096];

static unsigned int rnd_next(unsigned int *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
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

/* 窗口落哪个桶：八次随机符号投影，各取一位。 */
static unsigned int win_bucket(size_t start, size_t len, unsigned int *cnt,
                               unsigned short *list, unsigned int *nlist)
{
    unsigned int b = 0;
    unsigned int k;
    size_t i;
    unsigned int nl = 0;

    for (i = start; i < start + len; i++) {
        unsigned int c = g_ids[i];

        if (c >= g_V)
            continue;
        if (!cnt[c])
            list[nl++] = (unsigned short)c;
        cnt[c]++;
    }
    for (k = 0; k < NPROJ; k++) {
        int s = 0;
        unsigned int j;

        for (j = 0; j < nl; j++) {
            unsigned int c = list[j];

            /* 必须做正负投影：字频恒为正，取 0/1 的话和的符号永远是正的。 */
            if (g_R[k][c])
                s += (int)cnt[c];
            else
                s -= (int)cnt[c];
        }
        if (s > 0)
            b |= 1u << k;
    }
    for (i = 0; i < nl; i++)
        cnt[list[i]] = 0;
    *nlist = nl;
    return b;
}

int main(int argc, char **argv)
{
    const char *ids = NULL;
    size_t train = 40000000;
    size_t skip = 50000000;
    unsigned int probe = 200;
    unsigned int i;
    int a;
    unsigned int rs = 88172645u;
    unsigned int *cnt;
    unsigned short *list;
    unsigned int nlist;

    for (a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "--ids") && a + 1 < argc)
            ids = argv[++a];
        else if (!strcmp(argv[a], "--train") && a + 1 < argc)
            train = (size_t)strtoull(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--skip") && a + 1 < argc)
            skip = (size_t)strtoull(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--probe") && a + 1 < argc)
            probe = (unsigned int)atoi(argv[++a]);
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

    for (a = 0; a < NPROJ; a++)
        for (i = 0; i < g_V; i++)
            g_R[a][i] = (unsigned char)(rnd_next(&rs) & 1);

    cnt = (unsigned int *)calloc(g_V, sizeof(unsigned int));
    list = (unsigned short *)malloc(WIN * sizeof(unsigned short));
    g_tab = (unsigned int *)calloc((size_t)NB * g_V, sizeof(unsigned int));
    g_tt = (unsigned int *)calloc(NB, sizeof(unsigned int));
    g_bc = (unsigned int *)calloc((size_t)g_V * g_V, sizeof(unsigned int));
    g_bt = (unsigned int *)calloc(g_V, sizeof(unsigned int));
    if (!cnt || !list || !g_tab || !g_tt || !g_bc || !g_bt)
        return 1;

    for (i = 0; i + 1 < train; i++) {
        unsigned int x = g_ids[i];
        unsigned int y = g_ids[i + 1];

        if (x < g_V && y < g_V) {
            g_bc[(size_t)x * g_V + y]++;
            g_bt[x]++;
        }
    }

    {
        tg *t = tg_new(g_V);
        size_t w;

        if (!t || !tg_build(t, g_ids, train)) {
            fprintf(stderr, "tg build failed\n");
            return 1;
        }
        /* 建桶表：每 WIN 个字一个窗口，窗口之间不重叠。 */
        for (w = 0; w + WIN <= train; w += WIN) {
            unsigned int b = win_bucket(w, WIN, cnt, list, &nlist);
            size_t j;

            for (j = w; j < w + WIN; j++) {
                unsigned int c = g_ids[j];

                if (c < g_V) {
                    g_tab[(size_t)b * g_V + c]++;
                    g_tt[b]++;
                }
            }
        }
        {
            unsigned int nz = 0;
            unsigned int b;

            for (b = 0; b < NB; b++)
                if (g_tt[b])
                    nz++;
            fprintf(stderr, "非空桶 %u/%d\n", nz, NB);
        }

        {
            double fix[4] = { 0.0, 0.0, 0.0, 0.0 };   /* 三元损失的对照 */
            double mix[4] = { 0.0, 0.0, 0.0, 0.0 };
            double W[4] = { 0.10, 0.20, 0.30, 0.40 };
            unsigned int n = 0;
            size_t off = skip;

            while (n < probe && off + 2 < g_n) {
                unsigned int tgt = g_ids[off];
                unsigned int pa = g_ids[off - 2];
                unsigned int pb = g_ids[off - 1];
                unsigned int len = 0;
                const unsigned short *row;
                unsigned int hit;
                unsigned int D = 0;
                double p2;
                double p3;
                unsigned int b;
                double pB;
                int q;

                if (tgt >= g_V || pa >= g_V || pb >= g_V) {
                    off++;
                    continue;
                }
                p2 = ((double)g_bc[(size_t)pb * g_V + tgt] + 0.5)
                     / ((double)g_bt[pb] + 0.5 * (double)g_V);
                row = tg_row(t, pa, pb, &len);
                hit = tg_hit(row, len, tgt);
                for (i = 0; i < len; i++) {
                    unsigned int c = row[i];

                    if (c < g_V && !g_seen[c]) {
                        g_seen[c] = 1;
                        D++;
                    }
                }
                for (i = 0; i < len; i++)
                    if (row[i] < g_V)
                        g_seen[row[i]] = 0;
                if (len > 0 && D > 0) {
                    double esc = (double)D / ((double)len + (double)D);

                    p3 = (double)hit / ((double)len + (double)D) + esc * p2;
                } else {
                    p3 = p2;
                }
                b = win_bucket(off - WIN, WIN, cnt, list, &nlist);
                pB = ((double)g_tab[(size_t)b * g_V + tgt] + 0.5)
                     / ((double)g_tt[b] + 0.5 * (double)g_V);

                for (q = 0; q < 4; q++) {
                    double m = (1.0 - W[q]) * p3 + W[q] * pB;

                    fix[q] -= log(p3 > 1e-12 ? p3 : 1e-12);
                    mix[q] -= log(m > 1e-12 ? m : 1e-12);
                }
                off++;
                n++;
            }
            for (a = 0; a < 4; a++)
                fprintf(stderr, "w=%.1f 三元 %.3f 混话题 %.3f\n", W[a],
                        fix[a] / (double)n, mix[a] / (double)n);
        }

        tg_free(t);
    }

    return 0;
}
