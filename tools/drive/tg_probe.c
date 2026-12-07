/*
 * 三元字表的验收台：建表、算留出、按表生成。
 * 不碰网络，不训练，只回答"只靠数，能到几 nat、能说出什么话"。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "tg.h"

static int utf8_dec(const unsigned char *p, size_t n, unsigned int *cp);

static char *g_ch[4096];
static int g_nch;
static unsigned int g_V;
static unsigned int *g_bc;   /* [b*V+c] 二元计数 */
static unsigned int *g_bt;   /* [b] 以 b 起头的次数 */
static unsigned int *g_bu;   /* 单字次数 */

static unsigned short *g_ids;
static size_t g_n;

static double g_w[4096];
static unsigned char g_seen[4096];

static unsigned int g_rng = 2463534242u;

static double rnd01(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return (double)(g_rng >> 8) / 16777216.0;
}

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
    /*
     * 字表是无分隔、连成一片的 UTF-8，既不是一行一个也不是空格分开。
     * 只能按 UTF-8 一个字一个字切：前两次分别按行、按空白读，切出来只有
     * 1 个和 2 个"字"，宽度塌成 2，表等于空的，读数全作废。
     */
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

/* UTF-8 一个字，返回字节数 */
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

static unsigned int cp_to_id(unsigned int cp)
{
    char tmp[8];
    int k;
    int i;

    if (cp < 0x80) {
        tmp[0] = (char)cp;
        k = 1;
    } else if (cp < 0x800) {
        tmp[0] = (char)(0xC0 | (cp >> 6));
        tmp[1] = (char)(0x80 | (cp & 0x3F));
        k = 2;
    } else if (cp < 0x10000) {
        tmp[0] = (char)(0xE0 | (cp >> 12));
        tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[2] = (char)(0x80 | (cp & 0x3F));
        k = 3;
    } else {
        tmp[0] = (char)(0xF0 | (cp >> 18));
        tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[3] = (char)(0x80 | (cp & 0x3F));
        k = 4;
    }
    for (i = 0; i < g_nch; i++)
        if ((int)strlen(g_ch[i]) == k && !memcmp(g_ch[i], tmp, (size_t)k))
            return (unsigned int)i;
    return g_V - 1;
}

int main(int argc, char **argv)
{
    const char *ids = NULL;
    const char *vocab = NULL;
    const char *outpath = NULL;
    const char *prompt = NULL;
    size_t seed = 0;
    size_t train = 50000000;
    size_t skip = 61000000;
    unsigned int probe = 200;
    unsigned int gen = 0;
    double temp = 0.0;
    tg *t;
    int i;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--ids") && i + 1 < argc)
            ids = argv[++i];
        else if (!strcmp(argv[i], "--vocab") && i + 1 < argc)
            vocab = argv[++i];
        else if (!strcmp(argv[i], "--train") && i + 1 < argc)
            train = (size_t)strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--skip") && i + 1 < argc)
            skip = (size_t)strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--probe") && i + 1 < argc)
            probe = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--gen") && i + 1 < argc)
            gen = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--temp") && i + 1 < argc)
            temp = atof(argv[++i]);
        else if (!strcmp(argv[i], "--seed") && i + 1 < argc)
            seed = (size_t)strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--prompt") && i + 1 < argc)
            prompt = argv[++i];
        else if (!strcmp(argv[i], "--out") && i + 1 < argc)
            outpath = argv[++i];
    }
    if (!ids || !vocab || !load_vocab(vocab) || !load_ids(ids)) {
        fprintf(stderr, "need --ids and --vocab\n");
        return 1;
    }
    g_V = (unsigned int)g_nch + 1;
    fprintf(stderr, "vocab: %d 字, ids: %zu\n", g_nch, g_n);

    t = tg_new(g_V);
    if (!t || !tg_build(t, g_ids, train < g_n ? train : g_n)) {
        fprintf(stderr, "tg build failed\n");
        return 1;
    }
    fprintf(stderr, "三元 %llu 条\n", tg_total(t));

    g_bc = (unsigned int *)calloc((size_t)g_V * g_V, sizeof(unsigned int));
    g_bt = (unsigned int *)calloc(g_V, sizeof(unsigned int));
    g_bu = (unsigned int *)calloc(g_V, sizeof(unsigned int));
    {
        size_t k;
        size_t use = train < g_n ? train : g_n;

        for (k = 0; k + 1 < use; k++) {
            unsigned int a = g_ids[k];
            unsigned int b = g_ids[k + 1];

            if (a >= g_V || b >= g_V)
                continue;
            g_bc[(size_t)a * g_V + b]++;
            g_bt[a]++;
            g_bu[a]++;
        }
    }

    if (probe) {
        double s3 = 0.0, s2 = 0.0, sm = 0.0;
        unsigned int n = 0;
        size_t off = skip;

        while (n < probe && off + 2 < g_n) {
            unsigned int a = g_ids[off];
            unsigned int b = g_ids[off + 1];
            unsigned int c = g_ids[off + 2];
            unsigned int len = 0;
            const unsigned short *row = tg_row(t, a, b, &len);
            unsigned int hit = tg_hit(row, len, c);
            double p3;
            double p2;
            double m;

            if (a >= g_V || b >= g_V || c >= g_V) {
                off++;
                continue;
            }
            p2 = ((double)g_bc[(size_t)b * g_V + c] + 0.5)
                 / ((double)g_bt[b] + 0.5 * (double)g_V);
            /*
             * 平滑要落到二元分布上，不能落到均匀分布上：0.5*V 这一项
             * 等于往整个词表摊一千多个虚拟计数，只出现一次的三元组
             * 概率被压到万分之一，三元反而比二元还差。
             */
            {
                unsigned int j2;
                unsigned int D = 0;

                for (j2 = 0; j2 < len; j2++) {
                    unsigned int c2 = row[j2];

                    if (c2 < g_V && !g_seen[c2]) {
                        g_seen[c2] = 1;
                        D++;
                    }
                }
                for (j2 = 0; j2 < len; j2++)
                    if (row[j2] < g_V)
                        g_seen[row[j2]] = 0;
                /*
                 * PPM 逃逸：这个桶里出现过几个不同后继，就留几份"没把握"
                 * 交给二元。只出现一次且只有一个后继时，逃逸权重是一半，
                 * 而不是把整桶按对数压成近乎独热。
                 */
                if (len > 0 && D > 0) {
                    double esc = (double)D / ((double)len + (double)D);

                    p3 = (double)hit / ((double)len + (double)D) + esc * p2;
                } else {
                    p3 = p2;
                }
            }
            m = p3;
            s3 -= log(p3 > 1e-12 ? p3 : 1e-12);
            s2 -= log(p2 > 1e-12 ? p2 : 1e-12);
            sm -= log(m > 1e-12 ? m : 1e-12);
            off++;
            n++;
        }
        if (n)
            fprintf(stderr, "probe %u: 三元=%.3f 二元=%.3f 插值=%.3f\n", n,
                    s3 / n, s2 / n, sm / n);
    }

    if (gen) {
        unsigned char *buf = (unsigned char *)malloc((size_t)gen * 4 + 8);
        size_t used = 0;
        unsigned short win[16];
        int wn = 0;
        unsigned int a;
        unsigned int b;
        unsigned int k;
        unsigned int tally[4096];

        memset(tally, 0, sizeof tally);
        if (!buf)
            return 1;
        if (prompt) {
            const unsigned char *p = (const unsigned char *)prompt;
            size_t pn = strlen(prompt);
            size_t pi = 0;

            while (pi < pn) {
                unsigned int cp;
                int kk = utf8_dec(p + pi, pn - pi, &cp);

                if (!kk)
                    break;
                pi += (size_t)kk;
                win[wn % 16] = (unsigned short)cp_to_id(cp);
                wn++;
            }
        } else if (seed + 1 < g_n) {
            /*
             * Windows 把命令行参数按 ANSI 码页递进来，UTF-8 的中文会在这一层
             * 变成 GBK，"我们" 两个字一律解不出来，全落进未知位，段长十万却
             * 一条也选不中。起手改成按位置从 id 流里取两个字，绕开这一层。
             */
            win[0] = g_ids[seed];
            win[1] = g_ids[seed + 1];
            wn = 2;
        } else {
            win[0] = 0;
            win[1] = 0;
            wn = 2;
        }
        for (k = 0; k < gen; k++) {
            unsigned int len = 0;
            const unsigned short *row;
            unsigned int bestc = 0;
            unsigned int bestn = 0;
            unsigned int j;

            a = win[(wn - 2) % 16];
            b = win[(wn - 1) % 16];
            row = tg_row(t, a, b, &len);
            /* 段里同一个后继可能连着好几条，数一遍取最多的那个。 */
            for (j = 0; j < len; j++) {
                unsigned int c = row[j];

                if (c < g_V) {
                    tally[c]++;
                    if (tally[c] > bestn) {
                        bestn = tally[c];
                        bestc = c;
                    }
                }
            }
            /*
             * 给温度就按计数采样，不给温度就走贪心。
             * 贪心一旦踩进高频小段就没有回头路，每拍挑第一名必然重演；
             * 采样把第二名让出来，环才断得掉。
             */
            if (temp > 0.0 && bestn) {
                double tot = 0.0;
                double r;
                unsigned int pick = 0;

                for (j = 0; j < len; j++) {
                    unsigned int c = row[j];

                    if (c < g_V && !g_seen[c] && tally[c]) {
                        g_seen[c] = 1;
                        g_w[c] = pow((double)tally[c], 1.0 / temp);
                        tot += g_w[c];
                    }
                }
                if (tot > 0.0) {
                    r = rnd01() * tot;
                    for (j = 0; j < len; j++) {
                        unsigned int c = row[j];

                        if (c >= g_V || !g_seen[c])
                            continue;
                        g_seen[c] = 0;
                        r -= g_w[c];
                        if (r <= 0.0 && !pick)
                            pick = c;
                    }
                }
                if (pick)
                    bestc = pick;
            } else if (bestn) {
                unsigned int q;
                int hitr = 0;

                for (q = 0; q < 16 && q < (unsigned int)wn; q++)
                    if (win[(wn - 1 - (int)q) % 16] == bestc)
                        hitr = 1;
                if (hitr) {
                    unsigned int altn = 0;
                    unsigned int altc = 0;

                    for (j = 0; j < len; j++) {
                        unsigned int c = row[j];
                        unsigned int cnt;
                        unsigned int q2;
                        int bad = 0;

                        if (c >= g_V)
                            continue;
                        cnt = tg_hit(row, len, c);
                        for (q2 = 0; q2 < 16 && q2 < (unsigned int)wn; q2++)
                            if (win[(wn - 1 - (int)q2) % 16] == c)
                                bad = 1;
                        if (!bad && cnt > altn) {
                            altn = cnt;
                            altc = c;
                        }
                    }
                    if (altn) {
                        bestc = altc;
                        bestn = altn;
                    }
                }
            }
            for (j = 0; j < len; j++)
                tally[row[j]] = 0;
            if (!bestn) {
                unsigned int c;

                for (c = 0; c < g_V - 1; c++)
                    if (g_bc[(size_t)b * g_V + c] > bestn) {
                        bestn = g_bc[(size_t)b * g_V + c];
                        bestc = c;
                    }
            }

            win[wn % 16] = (unsigned short)bestc;
            wn++;
            if (bestc < (unsigned int)g_nch) {
                size_t l = strlen(g_ch[bestc]);

                if (used + l < (size_t)gen * 4) {
                    memcpy(buf + used, g_ch[bestc], l);
                    used += l;
                }
            }
        }
        if (outpath) {
            FILE *fp = fopen(outpath, "wb");

            if (fp) {
                size_t len = strlen(outpath);
                int txt = len > 4 && !strcmp(outpath + len - 4, ".txt");

                if (txt) {
                    const unsigned char bom[3] = { 0xEF, 0xBB, 0xBF };

                    fwrite(bom, 1, 3, fp);
                }
                fwrite(buf, 1, used, fp);
                fclose(fp);
                fprintf(stderr, "wrote: %s (%u bytes)\n", outpath,
                        (unsigned int)used);
            }
        }
        free(buf);
    }

    tg_free(t);
    return 0;
}
