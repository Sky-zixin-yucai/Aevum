/*
 * 词块层验收：把高频两字组合并成一个预测单位，再看"每字"的熵。
 *
 * 字层一个位置只看得到三个字，块层一个位置看到的是三个块——同样的窗口，
 * 覆盖的字数直接翻倍。代价是块内是查表确定的，不算进熵，所以读数必须
 * 换算成"每字 nat"才能和字层四比。
 *
 * 选块不训练：按二元互信息挑，互信息高的才是真搭配，"的了"这种高频但
 * 无信息的组合会被排掉。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "tg.h"

static unsigned short *g_ids;
static size_t g_n;
static unsigned int g_V;
static unsigned int g_K;          /* 块个数 */
static int *g_bmap;               /* [a*V+b] = 块序号，-1 表示不是块 */
static unsigned int *g_bc;        /* 字层二元计数，选块用 */
static char *g_ch[4096];
static int g_nch;

static int utf8_dec(const unsigned char *p, size_t n, unsigned int *cp)
{
    if (!n)
        return 0;
    if (p[0] < 0x80) {
        *cp = p[0];
        return 1;
    }
    if ((p[0] & 0xE0) == 0xC0 && n >= 2) {
        *cp = ((unsigned int)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
        return 2;
    }
    if ((p[0] & 0xF0) == 0xE0 && n >= 3) {
        *cp = ((unsigned int)(p[0] & 0x0F) << 12) | ((unsigned int)(p[1] & 0x3F) << 6)
              | (p[2] & 0x3F);
        return 3;
    }
    if ((p[0] & 0xF8) == 0xF0 && n >= 4) {
        *cp = ((unsigned int)(p[0] & 0x07) << 18) | ((unsigned int)(p[1] & 0x3F) << 12)
              | ((unsigned int)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        return 4;
    }
    *cp = 0xFFFD;
    return 1;
}

/* 字表是无分隔的连续 UTF-8，只能逐字切。 */
static int load_vocab(const char *path)
{
    FILE *f = fopen(path, "rb");
    const unsigned char *p;
    char *buf;
    long sz;
    size_t i = 0;
    int n = 0;

    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (char *)malloc((size_t)sz + 1);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        free(buf);
        return 0;
    }
    fclose(f);
    buf[sz] = 0;
    p = (const unsigned char *)buf;
    while (i < (size_t)sz && n < 4096) {
        unsigned int cp;
        int k = utf8_dec(p + i, (size_t)sz - i, &cp);

        if (!k)
            break;
        g_ch[n] = (char *)malloc((size_t)k + 1);
        if (!g_ch[n])
            break;
        memcpy(g_ch[n], p + i, (size_t)k);
        g_ch[n][k] = 0;
        n++;
        i += (size_t)k;
    }
    free(buf);
    g_nch = n;
    return n > 0;
}

typedef struct {
    int a;
    int b;
    double mi;
    unsigned int cnt;
} cand;

static int cmp_mi(const void *x, const void *y)
{
    const cand *p = (const cand *)x;
    const cand *q = (const cand *)y;

    if (p->mi < q->mi)
        return 1;
    if (p->mi > q->mi)
        return -1;
    return 0;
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

int main(int argc, char **argv)
{
    const char *ids = NULL;
    const char *vocab = NULL;
    const char *dump = NULL;
    size_t train = 40000000;
    size_t skip = 50000000;
    unsigned int probe = 200;
    unsigned int mincnt = 200;
    unsigned int i;
    int a;

    for (a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "--ids") && a + 1 < argc)
            ids = argv[++a];
        else if (!strcmp(argv[a], "--train") && a + 1 < argc)
            train = (size_t)strtoull(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--skip") && a + 1 < argc)
            skip = (size_t)strtoull(argv[++a], NULL, 10);
        else if (!strcmp(argv[a], "--probe") && a + 1 < argc)
            probe = (unsigned int)atoi(argv[++a]);
        else if (!strcmp(argv[a], "--blocks") && a + 1 < argc)
            g_K = (unsigned int)atoi(argv[++a]);
        else if (!strcmp(argv[a], "--mincnt") && a + 1 < argc)
            mincnt = (unsigned int)atoi(argv[++a]);
        else if (!strcmp(argv[a], "--dump") && a + 1 < argc)
            dump = argv[++a];
        else if (!strcmp(argv[a], "--vocab") && a + 1 < argc)
            vocab = argv[++a];
    }
    if (!ids || !load_ids(ids)) {
        fprintf(stderr, "need --ids\n");
        return 1;
    }
    if (train > g_n)
        train = g_n;
    if (!g_K)
        g_K = 2000;

    g_V = 2048;
    for (i = 0; i < train; i++)
        if (g_ids[i] >= g_V)
            g_V = (unsigned int)g_ids[i] + 1;
    if (vocab)
        load_vocab(vocab);

    g_bc = (unsigned int *)calloc((size_t)g_V * g_V, sizeof(unsigned int));
    if (!g_bc)
        return 1;
    for (i = 0; i + 1 < train; i++) {
        unsigned int x = g_ids[i];
        unsigned int y = g_ids[i + 1];

        if (x < g_V && y < g_V)
            g_bc[(size_t)x * g_V + y]++;
    }

    {
        unsigned int *bu = (unsigned int *)calloc(g_V, sizeof(unsigned int));
        cand *cd = (cand *)malloc((size_t)g_V * g_V * sizeof(cand));
        unsigned int nc = 0;
        unsigned int x;
        unsigned int y;
        double n = (double)(train - 1);

        if (!bu || !cd)
            return 1;
        for (i = 0; i + 1 < train; i++) {
            unsigned int t = g_ids[i];

            if (t < g_V)
                bu[t]++;
        }
        for (x = 0; x < g_V; x++) {
            if (!bu[x])
                continue;
            for (y = 0; y < g_V; y++) {
                unsigned int c = g_bc[(size_t)x * g_V + y];

                if (c < mincnt || !bu[y])
                    continue;
                cd[nc].a = (int)x;
                cd[nc].b = (int)y;
                cd[nc].cnt = c;
                /* 互信息：这个搭配比"两个字各自独立出现"高出多少。 */
                cd[nc].mi = log(((double)c * n)
                                / ((double)bu[x] * (double)bu[y]));
                nc++;
            }
        }
        qsort(cd, nc, sizeof(cand), cmp_mi);
        if (g_K > nc)
            g_K = nc;

        g_bmap = (int *)malloc((size_t)g_V * g_V * sizeof(int));
        if (!g_bmap)
            return 1;
        memset(g_bmap, 0xFF, (size_t)g_V * g_V * sizeof(int));
        for (i = 0; i < g_K; i++)
            g_bmap[(size_t)cd[i].a * g_V + (unsigned int)cd[i].b] = (int)i;
        fprintf(stderr, "候选 %u 对，取 %u 块；首块互信息 %.2f 第末块 %.2f\n",
                nc, g_K, cd[0].mi, cd[g_K - 1].mi);
        if (g_nch) {
            unsigned int s;

            fprintf(stderr, "前十二块：");
            for (s = 0; s < 12 && s < g_K; s++)
                fprintf(stderr, "%s%s ", g_ch[cd[s].a], g_ch[cd[s].b]);
            fprintf(stderr, "\n");
        }
        free(bu);
        free(cd);
    }

    {
        unsigned int Vb = g_V + g_K;
        unsigned short *blk = (unsigned short *)malloc(g_n * sizeof(unsigned short));
        size_t m = 0;
        tg *t;
        unsigned int *bc2;
        unsigned int *bt2;

        if (!blk)
            return 1;
        for (i = 0; i + 1 < g_n; i++) {
            unsigned int x = g_ids[i];
            unsigned int y = g_ids[i + 1];

            if (x < g_V && y < g_V) {
                int k = g_bmap[(size_t)x * g_V + y];

                if (k >= 0) {
                    blk[m++] = (unsigned short)(g_V + (unsigned int)k);
                    i++;
                    continue;
                }
            }
            blk[m++] = g_ids[i];
        }
        if (i < g_n)
            blk[m++] = g_ids[i];
        fprintf(stderr, "块流 %zu，压缩到 %.1f%%\n", m, 100.0 * (double)m / (double)g_n);

        if (dump) {
            FILE *fp = fopen(dump, "wb");

            if (!fp) {
                fprintf(stderr, "dump open failed\n");
                return 1;
            }
            fwrite(blk, sizeof(unsigned short), m, fp);
            fclose(fp);
            fprintf(stderr, "dump %zu 块 -> %s\n", m, dump);
            free(blk);
            return 0;
        }

        t = tg_new(Vb);
        if (!t || !tg_build(t, blk, train < m ? train : m)) {
            fprintf(stderr, "tg build failed\n");
            return 1;
        }
        bc2 = (unsigned int *)calloc((size_t)Vb * Vb, sizeof(unsigned int));
        bt2 = (unsigned int *)calloc(Vb, sizeof(unsigned int));
        if (!bc2 || !bt2)
            return 1;
        {
            size_t k;

            for (k = 0; k + 1 < (train < m ? train : m); k++) {
                unsigned int x = blk[k];
                unsigned int y = blk[k + 1];

                bc2[(size_t)x * Vb + y]++;
                bt2[x]++;
            }
        }

        {
            double loss = 0.0;
            double chars = 0.0;
            unsigned int n = 0;
            /*
             * 留出段自己合并从边界起，不能沿用训练段末尾的半个块。
             */
            size_t off = 0;
            size_t base = skip;

            while (base < m && blk[base] < g_V && base + 1 < m
                   && g_bmap[(size_t)g_ids[base] * g_V + g_ids[base + 1]] >= 0)
                base++;
            off = base;
            while (n < probe && off + 2 < m) {
                unsigned int tgt = blk[off];
                unsigned int pa = blk[off - 2];
                unsigned int pb = blk[off - 1];
                unsigned int len = 0;
                const unsigned short *row;
                unsigned int hit;
                double p2;
                double p3;
                double lam;
                double mm;

                if (tgt >= Vb || pa >= Vb || pb >= Vb) {
                    off++;
                    continue;
                }
                p2 = ((double)bc2[(size_t)pb * Vb + tgt] + 0.5)
                     / ((double)bt2[pb] + 0.5 * (double)Vb);
                row = tg_row(t, pa, pb, &len);
                hit = tg_hit(row, len, tgt);
                p3 = ((double)hit + 0.5 * p2) / ((double)len + 0.5);
                lam = (double)len / ((double)len + 8.0);
                mm = lam * p3 + (1.0 - lam) * p2;
                loss -= log(mm > 1e-12 ? mm : 1e-12);
                chars += (tgt >= g_V) ? 2.0 : 1.0;
                off++;
                n++;
            }
            if (n)
                fprintf(stderr, "块层插值 %.3f nat/块，%.3f nat/字（%u 块，每块 %.2f 字）\n",
                        loss / (double)n, loss / chars, n, chars / (double)n);
        }

        tg_free(t);
        free(bc2);
        free(bt2);
        free(blk);
    }

    return 0;
}
