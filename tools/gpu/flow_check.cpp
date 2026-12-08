/*
 * 多线程分片机的数据账：8 个片线程取出来的每一窗，都要在"顺序读同一批窗"
 * 建好的表里找到同一份内容（上下文 + 要预测的字一起算散列），而且不许重样。
 * 只读、不碰 GPU：丢窗、重窗、串窗（上下文配错目标字）三种毛病都躲不过去。
 */
#include "flow.h"

#define NW 4096
#define WW 65

typedef struct {
    unsigned long long h;
    int used;
} ent;

static unsigned long long whash(const unsigned short *w, int n)
{
    unsigned long long h = 1469598103934665603ull;
    int i;

    for (i = 0; i < n; i++) {
        h ^= (unsigned long long)w[i];
        h *= 1099511628211ull;
    }
    return h;
}

static int cmp_ent(const void *a, const void *b)
{
    unsigned long long x = ((const ent *)a)->h;
    unsigned long long y = ((const ent *)b)->h;

    return x < y ? -1 : (x > y ? 1 : 0);
}

static ent *find_free(ent *tab, int n, unsigned long long h)
{
    int lo = 0, hi = n - 1;
    int p, q;

    while (lo <= hi) {
        int mid = (lo + hi) / 2;

        if (tab[mid].h == h) {
            /* 相同内容的窗在语料里本来就可能重复，取一个还没用过的格子 */
            p = mid;
            while (p > 0 && tab[p - 1].h == h)
                p--;
            q = mid;
            while (q + 1 < n && tab[q + 1].h == h)
                q++;
            for (; p <= q; p++)
                if (!tab[p].used)
                    return &tab[p];
            return &tab[mid];
        }
        if (tab[mid].h < h)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return NULL;
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "build/part0.u16";
    ent *tab;
    FILE *f;
    int w, ntab = 0;
    ae_flow_mt mt;
    unsigned short *ctx;
    unsigned int *tgt;
    long long got = 0;
    int bad = 0, dup = 0, unused = 0;

    tab = (ent *)calloc(NW, sizeof(ent));
    ctx = (unsigned short *)calloc((size_t)1024 * (WW - 1),
                                   sizeof(unsigned short));
    tgt = (unsigned int *)calloc(1024, sizeof(unsigned int));
    f = fopen(path, "rb");
    if (!tab || !ctx || !tgt || !f) {
        fprintf(stderr, "no memory/file\n");
        return 1;
    }

    for (w = 0; w < NW; w++) {
        unsigned short buf[WW];

        if (fseek(f, (long long)w * 8 * 2, SEEK_SET) != 0 ||
            fread(buf, 2, WW, f) != WW) {
            fprintf(stderr, "short read %d\n", w);
            return 1;
        }
        tab[ntab].h = whash(buf, WW);
        tab[ntab].used = 0;
        ntab++;
    }
    fclose(f);
    qsort(tab, (size_t)ntab, sizeof(ent), cmp_ent);
    {
        int same = 0;

        for (w = 1; w < ntab; w++)
            if (tab[w].h == tab[w - 1].h)
                same++;
        printf("顺序表里本身重复的窗：%d\n", same);
    }

    if (!ae_flow_mt_open(&mt, path, 0, 8, NW, 1e9, 8, 2048, WW)) {
        fprintf(stderr, "open failed\n");
        return 1;
    }
    while (1) {
        int k = ae_flow_mt_take(&mt, ctx, tgt, 1024);
        int i, j;

        if (k == 0)
            break;
        for (i = 0; i < k; i++) {
            unsigned short win[WW];
            ent *hit;

            for (j = 0; j < WW - 1; j++)
                win[j] = ctx[(size_t)i * (WW - 1) + j];
            win[WW - 1] = (unsigned short)tgt[i];
            hit = find_free(tab, ntab, whash(win, WW));
            if (hit == NULL)
                bad++;
            else if (hit->used)
                dup++;
            else
                hit->used = 1;
        }
        got += k;
    }
    ae_flow_mt_close(&mt);

    {
        int t;

        unused = 0;
        for (t = 0; t < ntab; t++)
            if (!tab[t].used)
                unused++;
    }

    printf("兑现 %lld 窗，顺序表 %d 窗；对不上 %d，重合 %d，没取到 %d\n", got,
           ntab, bad, dup, unused);
    printf("%s\n", (got == ntab && bad == 0 && unused == 0)
                       ? "逐窗对得上，无重无漏"
                       : "有问题");
    return (got == ntab && bad == 0 && unused == 0) ? 0 : 1;
}
