#include "lang_tg.h"

#include <stdlib.h>
#include <string.h>

struct tg {
    unsigned int V;
    unsigned long long total;
    unsigned int *start;      /* V*V+1 */
    unsigned short *suc;      /* total 条，按出现顺序 */
};

tg *tg_new(unsigned int vocab)
{
    tg *t;

    if (vocab == 0 || vocab > 4096u)
        return NULL;
    t = (tg *)calloc(1, sizeof(*t));
    if (!t)
        return NULL;
    t->V = vocab;
    t->start = (unsigned int *)calloc((size_t)vocab * vocab + 1,
                                     sizeof(unsigned int));
    if (!t->start) {
        free(t);
        return NULL;
    }
    return t;
}

void tg_free(tg *t)
{
    if (!t)
        return;
    free(t->start);
    free(t->suc);
    free(t);
}

int tg_build(tg *t, const unsigned short *ids, size_t n)
{
    size_t i;
    size_t nb;
    unsigned int *cur;

    if (!t || !ids || n < 3)
        return 0;
    free(t->suc);
    t->suc = NULL;
    memset(t->start, 0, ((size_t)t->V * t->V + 1) * sizeof(unsigned int));

    /* 先数每个 (a,b) 桶多大。start 往后错一格，前缀和一次就成下标。 */
    for (i = 0; i + 2 < n; i++) {
        unsigned int a = ids[i];
        unsigned int b = ids[i + 1];

        if (a >= t->V || b >= t->V)
            continue;
        t->start[(size_t)a * t->V + b + 1]++;
    }
    nb = (size_t)t->V * t->V;
    for (i = 1; i <= nb; i++)
        t->start[i] += t->start[i - 1];
    t->total = t->start[nb];
    if (!t->total)
        return 0;

    t->suc = (unsigned short *)malloc((size_t)t->total * sizeof(unsigned short));
    if (!t->suc)
        return 0;
    cur = (unsigned int *)malloc(nb * sizeof(unsigned int));
    if (!cur)
        return 0;
    memcpy(cur, t->start, nb * sizeof(unsigned int));
    for (i = 0; i + 2 < n; i++) {
        unsigned int a = ids[i];
        unsigned int b = ids[i + 1];
        unsigned int c = ids[i + 2];
        unsigned int k;

        if (a >= t->V || b >= t->V || c >= t->V)
            continue;
        k = (size_t)a * t->V + b;
        t->suc[cur[k]++] = (unsigned short)c;
    }
    free(cur);
    return 1;
}

const unsigned short *tg_row(const tg *t, unsigned int a, unsigned int b,
                             unsigned int *len)
{
    unsigned int k;
    unsigned int s;
    unsigned int e;

    if (!t || !t->suc || a >= t->V || b >= t->V) {
        if (len)
            *len = 0;
        return NULL;
    }
    k = (size_t)a * t->V + b;
    s = t->start[k];
    e = t->start[k + 1];
    if (len)
        *len = e - s;
    return e > s ? t->suc + s : NULL;
}

unsigned int tg_hit(const unsigned short *row, unsigned int len, unsigned int c)
{
    unsigned int i;
    unsigned int k = 0;

    if (!row)
        return 0;
    for (i = 0; i < len; i++)
        if (row[i] == c)
            k++;
    return k;
}

unsigned int tg_vocab(const tg *t)
{
    return t ? t->V : 0;
}

unsigned long long tg_total(const tg *t)
{
    return t ? t->total : 0;
}
