/*
 * 变阶验收台：后缀数组上查任意长度的上下文。
 *
 * 定阶表的桶数是 V^阶，三阶以后就摆不下。后缀数组把整段语料排一次序，
 * 任何长度的前缀都落在一个连续区间里，区间长度就是出现次数——阶数不再
 * 是编译期常量，而是每次查的时候现决定。一次建好，之后几阶都能查。
 *
 * 只回答"多看几个字，留出能降多少"。不训练，不碰网络。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static unsigned short *g_ids;
static size_t g_n;
static unsigned int g_V;
static unsigned int *g_bc;   /* 二元计数 */
static unsigned int *g_bt;

static size_t g_san;   /* 后缀数组覆盖的长度，比较时不能越过它 */
static unsigned char *g_dse;   /* 不同后继标记，按词表大小分配 */
static unsigned int *g_cu;     /* 单字计数，大词表时当退路 */
static double g_pu_n;

static int sccmp(size_t a, size_t pa, unsigned int L)
{
    unsigned int j;

    for (j = 0; j < L; j++) {
        if (a + j >= g_san)
            return -1;
        if (g_ids[a + j] != g_ids[pa + j])
            return g_ids[a + j] < g_ids[pa + j] ? -1 : 1;
    }
    return 0;
}

static size_t lower_bound(const unsigned int *sa, size_t n, size_t pa,
                          unsigned int L)
{
    size_t lo = 0;
    size_t hi = n;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;

        if (sccmp(sa[mid], pa, L) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static size_t upper_bound(const unsigned int *sa, size_t n, size_t pa,
                          unsigned int L)
{
    size_t lo = 0;
    size_t hi = n;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;

        if (sccmp(sa[mid], pa, L) <= 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/*
 * 倍增法：每轮把"长度 k 的两段"当作一对关键字基数排序。
 * 一轮 O(n)，总共 log n 轮；四千万字在十几秒量级。
 */
static unsigned int *build_sa(size_t n, unsigned int sigma)
{
    unsigned int *sa = (unsigned int *)malloc((size_t)n * sizeof(unsigned int));
    unsigned int *sa2 = (unsigned int *)malloc((size_t)n * sizeof(unsigned int));
    unsigned int *rank = (unsigned int *)malloc((size_t)n * sizeof(unsigned int));
    unsigned int *nr = (unsigned int *)malloc((size_t)n * sizeof(unsigned int));
    unsigned int *cnt;
    size_t i;
    size_t k;
    unsigned int m;

    if (!sa || !sa2 || !rank || !nr)
        return NULL;
    if (sigma < g_V)
        sigma = g_V;
    /* 名次每轮重排后会涨到接近 n，计数桶必须按 n 预留，不能按词表宽度。 */
    cnt = (unsigned int *)calloc((size_t)n + 1, sizeof(unsigned int));
    if (!cnt)
        return NULL;

    for (i = 0; i < n; i++) {
        sa[i] = (unsigned int)i;
        rank[i] = g_ids[i];
    }

    /*
     * 第一轮的第二关键字依赖"sa 已按单字排好"，不先排一次，sa2 的
     * 生成顺序就是乱的，整张后缀数组静默错位，二分回去永远是空区间。
     */
    memset(cnt, 0, ((size_t)n + 1) * sizeof(unsigned int));
    for (i = 0; i < n; i++)
        cnt[rank[i]]++;
    for (i = 1; i < sigma; i++)
        cnt[i] += cnt[i - 1];
    for (i = n; i-- > 0;)
        sa[--cnt[rank[i]]] = (unsigned int)i;

    for (k = 1; k < n; k <<= 1) {
        size_t p = 0;
        size_t j;
        unsigned int r;

        /* 第二关键字：从 n-k 起的短后缀排最前，其余按上一轮的名次搬。 */
        for (i = (n > k) ? n - k : 0; i < n; i++)
            sa2[p++] = (unsigned int)i;
        for (i = 0; i < n; i++)
            if (sa[i] >= k)
                sa2[p++] = sa[i] - (unsigned int)k;

        memset(cnt, 0, ((size_t)sigma + 1) * sizeof(unsigned int));
        for (i = 0; i < n; i++)
            cnt[rank[sa2[i]]]++;
        for (i = 1; i < (size_t)sigma; i++)
            cnt[i] += cnt[i - 1];
        for (i = n; i-- > 0;)
            sa[--cnt[rank[sa2[i]]]] = sa2[i];

        nr[sa[0]] = 0;
        r = 0;
        for (i = 1; i < n; i++) {
            unsigned int a = sa[i - 1];
            unsigned int b = sa[i];

            if (rank[a] != rank[b]) {
                r++;
            } else {
                unsigned int ra = (a + (unsigned int)k < (unsigned int)n)
                                      ? rank[a + (unsigned int)k] : 0xFFFFFFFFu;
                unsigned int rb = (b + (unsigned int)k < (unsigned int)n)
                                      ? rank[b + (unsigned int)k] : 0xFFFFFFFFu;

                if (ra != rb)
                    r++;
            }
            nr[b] = r;
        }
        {
            unsigned int *t = rank;

            rank = nr;
            nr = t;
        }
        (void)j;
        if (r + 1 >= n)
            break;
        sigma = r + 1;
    }

    free(sa2);
    free(rank);
    free(nr);
    free(cnt);
    return sa;
}

/*
 * 一个符号的概率，直接问后缀数组：L=1 的区间里数命中与不同后继。
 * 词表大到摆不下 V×V 时，它就是二元的退路。
 */
static double p_sa_one(const unsigned int *sa, size_t n, size_t pos,
                       unsigned int tgt)
{
    size_t lo;
    size_t hi;
    size_t j;
    double total = 0.0;
    double D = 0.0;
    double hit = 0.0;
    double pu;

    pu = ((double)g_cu[tgt] + 0.5) / (g_pu_n + 0.5 * (double)g_V);
    if (pos < 1 || tgt >= g_V)
        return pu;
    lo = lower_bound(sa, n, pos - 1, 1);
    hi = upper_bound(sa, n, pos - 1, 1);
    for (j = lo; j < hi; j++) {
        size_t idx = sa[j];
        unsigned int nx;

        if (idx + 1 >= n)
            continue;
        nx = g_ids[idx + 1];
        if (nx >= g_V)
            continue;
        total += 1.0;
        if (!g_dse[nx]) {
            g_dse[nx] = 1;
            D += 1.0;
        }
        if (nx == tgt)
            hit += 1.0;
    }
    for (j = lo; j < hi; j++)
        if (sa[j] + 1 < n && g_ids[sa[j] + 1] < g_V)
            g_dse[g_ids[sa[j] + 1]] = 0;
    if (total > 0.0 && D > 0.0)
        return hit / (total + D) + D / (total + D) * pu;
    return pu;
}

int main(int argc, char **argv)
{
    const char *ids = NULL;
    size_t train = 10000000;
    size_t skip = 50000000;
    unsigned int probe = 200;
    unsigned int *sa;
    FILE *f;
    long fsz;
    size_t i;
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
    }
    if (!ids) {
        fprintf(stderr, "need --ids\n");
        return 1;
    }

    f = fopen(ids, "rb");
    if (!f)
        return 1;
    fseek(f, 0, SEEK_END);
    fsz = ftell(f);
    fseek(f, 0, SEEK_SET);
    g_n = (size_t)fsz / sizeof(unsigned short);
    g_ids = (unsigned short *)malloc((size_t)fsz);
    if (!g_ids || fread(g_ids, 1, (size_t)fsz, f) != (size_t)fsz) {
        fclose(f);
        return 1;
    }
    fclose(f);
    if (train > g_n)
        train = g_n;

    g_V = 2048;
    for (i = 0; i < train; i++)
        if (g_ids[i] >= g_V)
            g_V = (unsigned int)g_ids[i] + 1;
    g_dse = (unsigned char *)calloc(g_V, 1);
    g_cu = (unsigned int *)calloc(g_V, sizeof(unsigned int));
    if (!g_dse || !g_cu)
        return 1;
    for (i = 0; i < train; i++)
        if (g_ids[i] < g_V)
            g_cu[g_ids[i]]++;
    g_pu_n = (double)train;

    /* 后缀数组建立在训练段上，长度就是 train；后面查模式只看这一段的写法。 */
    fprintf(stderr, "build sa: n=%zu V=%u\n", train, g_V);
    {
        size_t full = g_n;

        g_san = train;
        g_n = train;
        sa = build_sa(train, g_V);
        g_n = full;
    }
    if (!sa) {
        fprintf(stderr, "sa failed\n");
        return 1;
    }
    fprintf(stderr, "sa done\n");

    /* 词表大的时候 V×V 摆不下，二元退路改由后缀数组现查。 */
    if (g_V <= 4096) {
        g_bc = (unsigned int *)calloc((size_t)g_V * g_V, sizeof(unsigned int));
        g_bt = (unsigned int *)calloc(g_V, sizeof(unsigned int));
        if (!g_bc || !g_bt)
            return 1;
        for (i = 0; i + 1 < train; i++) {
            unsigned int x = g_ids[i];
            unsigned int y = g_ids[i + 1];

            if (x < g_V && y < g_V) {
                g_bc[(size_t)x * g_V + y]++;
                g_bt[x]++;
            }
        }
    }

    {
        unsigned int K[4] = { 1, 2, 4, 8 };
        double sum[4] = { 0.0, 0.0, 0.0, 0.0 };
        double smix[4] = { 0.0, 0.0, 0.0, 0.0 };
        double bestsum[4] = { 0.0, 0.0, 0.0, 0.0 };
        size_t nok[4] = { 0, 0, 0, 0 };
        unsigned int n = 0;
        size_t off = skip;

        while (n < probe && off + 1 < g_n) {
            unsigned int tgt = g_ids[off];
            double p2;
            int q;

            if (tgt >= g_V) {
                off++;
                continue;
            }
            p2 = g_bc
                 ? (((double)g_bc[(size_t)g_ids[off - 1] * g_V + tgt] + 0.5)
                    / ((double)g_bt[g_ids[off - 1]] + 0.5 * (double)g_V))
                 : p_sa_one(sa, train, off, tgt);
            for (q = 0; q < 4; q++) {
                unsigned int Lmax = K[q];
                unsigned int L;
                unsigned int bestlen = 0;
                size_t blo = 0;
                size_t bhi = 0;

                for (L = 1; L <= Lmax && L <= off; L++) {
                    size_t lo;
                    size_t hi;

                    if (g_ids[off - L] >= g_V)
                        break;
                    lo = lower_bound(sa, train, off - L, L);
                    hi = upper_bound(sa, train, off - L, L);
                    if (hi > lo) {
                        bestlen = L;
                        blo = lo;
                        bhi = hi;
                    } else {
                        break;
                    }
                }
                if (bestlen) {
                    size_t j;
                    double hit = 0.0;
                    double total = 0.0;   /* 这个区间里有效后继的条数 */
                    double D = 0.0;       /* 不同后继几个，逃逸强度就是它 */
                    double p;
                    double m;

                    for (j = blo; j < bhi; j++) {
                        size_t idx = sa[j];
                        unsigned int nx;

                        if (idx + bestlen >= train)
                            continue;
                        nx = g_ids[idx + bestlen];
                        total += 1.0;
                        if (!g_dse[nx]) {
                            g_dse[nx] = 1;
                            D += 1.0;
                        }
                        if (nx == tgt)
                            hit += 1.0;
                    }
                    for (j = blo; j < bhi; j++) {
                        size_t idx = sa[j];

                        if (idx + bestlen < train)
                            g_dse[g_ids[idx + bestlen]] = 0;
                    }
                    /*
                     * PPM 逃逸：见过几个不同后继就留几份"没把握"。
                     * 只出现一次、且只有一个后继时，D/(n+D) 是 一半，
                     * 不是我上一版按桶长写死的百分之七。
                     */
                    if (total > 0.0 && D > 0.0) {
                        double esc = D / (total + D);

                        p = hit / (total + D) + esc * p2;
                    } else {
                        p = p2;
                    }
                    m = p;
                    sum[q] -= log(p > 1e-12 ? p : 1e-12);
                    smix[q] -= log(m > 1e-12 ? m : 1e-12);
                    bestsum[q] += (double)bestlen;
                    nok[q]++;
                } else {
                    sum[q] -= log(p2 > 1e-12 ? p2 : 1e-12);
                    smix[q] -= log(p2 > 1e-12 ? p2 : 1e-12);
                }
            }
            off++;
            n++;
        }
        for (a = 0; a < 4; a++)
            if (nok[a])
                fprintf(stderr, "L<=%u: 裸 %.3f 插值 %.3f (命中 %zu/%u, 平均最长 %.1f)\n",
                        K[a], sum[a] / (double)n, smix[a] / (double)n,
                        nok[a], n, bestsum[a] / (double)nok[a]);
    }

    free(sa);
    free(g_bc);
    free(g_bt);
    free(g_ids);
    return 0;
}
