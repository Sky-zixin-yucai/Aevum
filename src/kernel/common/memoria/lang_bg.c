#include "lang_bg.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * 加的是 log(1+次数)，不是 log 概率。
 *
 * 除以总数对同一个"上一个字"是常数，softmax 对整行常数不敏感，除不除
 * 结果一样——既然如此就不除。留在这个形式里，表只做一件事：给见过的
 * 后继抬分，抬多少跟着次数对数走。没见过的原位不动，网络自己的分数
 * 照常说话。没有乘除、没有归一，只有一处 log 和一处加法。
 */

#define BG_ONE (1u << 20)
#define BG_CAP (4u * BG_ONE)
#define BG_MAGIC 0x42475431u  /* "BGT1" */

static double bg_w = 1.0;

void bg_set_weight(double w)
{
    bg_w = w;
}

struct bg {
    unsigned int vocab;
    unsigned int *cnt;   /* vocab × vocab */
    unsigned int *uni;
};

bg *bg_new(unsigned int vocab)
{
    bg *t;

    if (vocab == 0 || vocab > (1u << 16))
        return NULL;
    t = (bg *)calloc(1, sizeof(*t));
    if (!t)
        return NULL;
    t->vocab = vocab;
    t->cnt = (unsigned int *)calloc((size_t)vocab * vocab, sizeof(unsigned int));
    t->uni = (unsigned int *)calloc(vocab, sizeof(unsigned int));
    if (!t->cnt || !t->uni) {
        bg_free(t);
        return NULL;
    }
    return t;
}

void bg_free(bg *t)
{
    if (!t)
        return;
    free(t->cnt);
    free(t->uni);
    free(t);
}

int bg_build(bg *t, const unsigned short *ids, size_t n, unsigned int vocab)
{
    size_t i;

    if (!t || !ids || n < 2 || vocab != t->vocab)
        return 0;
    memset(t->cnt, 0, (size_t)vocab * vocab * sizeof(unsigned int));
    memset(t->uni, 0, (size_t)vocab * sizeof(unsigned int));
    for (i = 0; i + 1 < n; i++) {
        unsigned int a = ids[i];
        unsigned int b = ids[i + 1];

        if (a >= vocab || b >= vocab)
            continue;
        t->cnt[(size_t)a * vocab + b]++;
        t->uni[a]++;
    }
    return 1;
}

int bg_save(const bg *t, const char *path)
{
    FILE *f;
    unsigned int hdr[2];

    if (!t || !path)
        return 0;
    f = fopen(path, "wb");
    if (!f)
        return 0;
    hdr[0] = BG_MAGIC;
    hdr[1] = t->vocab;
    if (fwrite(hdr, sizeof(hdr), 1, f) != 1) {
        fclose(f);
        return 0;
    }
    if (fwrite(t->cnt, sizeof(unsigned int), (size_t)t->vocab * t->vocab, f)
        != (size_t)t->vocab * t->vocab) {
        fclose(f);
        return 0;
    }
    fclose(f);
    return 1;
}

bg *bg_load(const char *path)
{
    FILE *f;
    unsigned int hdr[2];
    bg *t;

    if (!path)
        return NULL;
    f = fopen(path, "rb");
    if (!f)
        return NULL;
    if (fread(hdr, sizeof(hdr), 1, f) != 1 || hdr[0] != BG_MAGIC) {
        fclose(f);
        return NULL;
    }
    t = bg_new(hdr[1]);
    if (!t) {
        fclose(f);
        return NULL;
    }
    if (fread(t->cnt, sizeof(unsigned int), (size_t)t->vocab * t->vocab, f)
        != (size_t)t->vocab * t->vocab) {
        fclose(f);
        bg_free(t);
        return NULL;
    }
    fclose(f);
    return t;
}

void bg_bias(const bg *t, const unsigned short *ctx, int base, mem_fx *out)
{
    const unsigned int *row;
    unsigned int c;
    unsigned int i;
    unsigned int n;
    unsigned int tot = 0;
    double den;

    if (!t || !ctx || !out)
        return;
    n = t->vocab;
    for (i = 0; i < n; i++)
        out[i] = 0;
    if (base < 1)
        return;
    c = ctx[base];   /* base 是"当作末位"的那一格，下一个字才是目标 */
    if (c >= n)
        return;
    row = t->cnt + (size_t)c * n;
    for (i = 0; i < n; i++)
        tot += row[i];
    if (!tot)
        return;
    /*
     * 整行都是完整的对数概率，跟网络分数直接相加，等于两个分布相乘。
     * 先前试过"只抬见过的、以本行最热为 0 点"，两头都不对：抬得高变成独热，
     * 不压又太散；留出从 6.7 一路掉到 7.5/7.9。整行给全，才跟 softmax 同尺度。
     */
    den = log((double)tot + 0.5 * (double)n);
    for (i = 0; i < n; i++)
        out[i] = (mem_fx)((log((double)row[i] + 0.5) - den) * (double)BG_ONE * bg_w);
}
unsigned int bg_vocab(const bg *t)
{
    return t ? t->vocab : 0;
}
