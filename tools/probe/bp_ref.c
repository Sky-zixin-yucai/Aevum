/*
 * CPU 侧的定点前向真值：给 GPU 核写完之后逐样本对拍用的。
 *
 * 不新增任何网络接口：每个窗口都从磁盘的整份模型字节重新装载一次，
 * 再交给 bp_train_par 走一步。这样拿到的是"这份权重下这一窗的损失"，
 * 权重不会被上一步改动污染，也不会用到串行路径里的注意力分支。
 * 并行路径本来就是按样本独立前向，正好是 GPU 要复刻的那一段。
 *
 *   bp_ref <model.act> <corpus.u16> [起始字偏移] [窗口间隔]    逐窗损失
 *   bp_ref dump <model.act> <corpus.u16> [偏移]                中间量（排错用）
 *
 * 输出每行：ref <第几窗> <千分比损失>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lang.h"

#define NW 8

/* bp.c 里是私有的形状常量，这里照抄一份，只用于排错和生产中间量。 */
#ifndef BONE
#define BONE (1 << 20)
#define BSHIFT 20
#define BP_L1 4096
#define BP_L1W 16
#define BP_L2W 16
#define BPCV_N 6
#define BPCV_W 1
#define BP_ACLAMP ((long long)64 * BONE)
#endif

/* 和 .act 里的排布一一对应，只读不写。 */
struct arr {
    const int *e;
    const int *w1;
    const int *cfw;
    const int *cvk;
    const int *cn;
    const int *cs;
    const int *w2;
    const int *b1;
    const int *wp;
    const int *b2;
    const int *pos;
};

static struct arr split(const unsigned char *blob)
{
    struct arr a;
    const unsigned char *p = blob + 8;
    size_t i = 0;

#define TAKE(field, cnt)                     \
    do {                                     \
        a.field = (const int *)(p + i * 4);   \
        i += (size_t)(cnt);                  \
    } while (0)
    TAKE(e, (size_t)BP_OUT * BP_EMB);
    TAKE(w1, (size_t)BP_HID * BP_IN);
    TAKE(cfw, (size_t)BP_HID * BP_IN);
    TAKE(cvk, (size_t)BP_HID * BPCV_N * BPCV_W * BP_EMB);
    TAKE(cn, (size_t)BP_HID * BPCV_N);
    TAKE(cs, (size_t)BP_HID);
    TAKE(w2, (size_t)BP_HID * BP_L2W);
    TAKE(b1, (size_t)BP_HID);
    TAKE(wp, (size_t)BP_HID * BP_EMB);
    TAKE(b2, (size_t)BP_OUT);
#undef TAKE
    p += i * 4;
    p += (size_t)BP_OUT * BP_EMB + (size_t)BP_HID * BP_IN +
         (size_t)BP_HID * BP_EMB;
    a.pos = (const int *)p;
    return a;
}

static long long aclamp(long long v)
{
    if (v > (long long)BP_ACLAMP)
        return (long long)BP_ACLAMP;
    if (v < -(long long)BP_ACLAMP)
        return -(long long)BP_ACLAMP;
    return v;
}

/* 把并行前向拆成可打印的阶段，逐步和 GPU 侧对。 */
static void dump_math(const struct arr *a, const unsigned short *ctx,
                      unsigned int tgt)
{
    int px[BP_IN];
    int cfd[BP_IN];
    int a1[BP_L1];
    int cvc[BP_HID * BPCV_N];
    int hz[BP_HID];
    int zp[BP_EMB];
    int pl[BP_OUT];
    int k;
    int i;
    int u;

    for (k = 0; k < BP_CTX - ATT_TAIL; k++)
        (void)k;
    for (i = 0; i < BP_IN; i++) {
        int t = BP_CTX - ATT_TAIL + (i >> 6);
        int c = i & (BP_EMB - 1);

        px[i] = (int)aclamp((long long)a->e[(size_t)ctx[t] * BP_EMB + c] +
                            a->pos[(size_t)t * BP_EMB + c]);
    }
    for (i = 0; i < BP_IN; i++) {
        int f = i >> 6;
        int c = i & (BP_EMB - 1);
        long long v = f > 0 ? ((long long)px[i] - px[(size_t)(f - 1) * BP_EMB + c]) * 4 : 0;

        cfd[i] = (int)((v * (long long)BONE) / ((long long)BONE + (v < 0 ? -v : v)));
    }
    for (u = 0; u < BP_HID; u++) {
        int n;

        for (n = 0; n < BPCV_N; n++) {
            long long acc = 0;
            int j;

            for (j = 0; j < BPCV_W; j++)
                for (i = 0; i < BP_EMB; i++)
                    acc += (long long)a->cvk[(((size_t)u * BPCV_N + n) * BPCV_W + j) * BP_EMB + i] *
                           px[(size_t)(ATT_TAIL - BPCV_N * BPCV_W + n * BPCV_W + j) * BP_EMB + i];
            {
                long long vn = aclamp(acc >> BSHIFT);
                long long m = vn < 0 ? -vn : vn;

                cvc[u * BPCV_N + n] = (int)((vn * (long long)BONE) / ((long long)BONE + m));
            }
        }
    }
    for (k = 0; k < BP_L1; k++) {
        long long acc = 0;
        int j;

        for (j = 0; j < BP_L1W; j++)
            acc += ((long long)a->w1[(size_t)k * BP_L1W + j] *
                    px[(size_t)((k * BP_L1W + j) & (BP_IN - 1))]) >> BSHIFT;
        {
            long long vn = aclamp(acc);
            long long m = vn < 0 ? -vn : vn;

            a1[k] = (int)((vn * (long long)BONE) / ((long long)BONE + m));
        }
    }
    for (u = 0; u < BP_HID; u++) {
        long long z = a->b1[u];
        long long ds = 0;

        for (i = 0; i < BP_L2W; i++)
            z += ((long long)a->w2[(size_t)u * BP_L2W + i] *
                  a1[(size_t)((i * BP_HID + u) & (BP_L1 - 1))]) >> BSHIFT;
        for (i = 0; i < BP_IN; i++)
            ds += ((long long)a->cfw[(size_t)u * BP_IN + i] * cfd[i]) >> BSHIFT;
        {
            long long csn = aclamp(ds);

            z += ((long long)a->cs[u] * csn) >> BSHIFT;
        }
        for (i = 0; i < BPCV_N; i++)
            z += ((long long)a->cn[(size_t)u * BPCV_N + i] * cvc[u * BPCV_N + i]) >> BSHIFT;
        {
            long long vz = aclamp(z);
            long long m = vz < 0 ? -vz : vz;

            hz[u] = (int)((vz * (long long)BONE) / ((long long)BONE + m));
        }
    }
    for (k = 0; k < BP_EMB; k++) {
        long long acc = 0;

        for (u = 0; u < BP_HID; u++)
            acc += (long long)a->wp[(size_t)u * BP_EMB + k] * hz[u];
        zp[k] = (int)aclamp(acc >> BSHIFT);
    }
    for (i = 0; i < BP_OUT; i++) {
        long long acc = (long long)a->b2[i];
        int c;

        for (c = 0; c < BP_EMB; c++)
            acc += ((long long)a->e[(size_t)i * BP_EMB + c] * zp[c]) >> BSHIFT;
        pl[i] = (int)aclamp(acc);
    }

    printf("px   %d %d %d %d\n", px[0], px[1], px[2], px[3]);
    printf("cfd  %d %d %d %d\n", cfd[0], cfd[1], cfd[2], cfd[3]);
    printf("a1   %d %d %d %d\n", a1[0], a1[1], a1[2], a1[3]);
    printf("hz   %d %d %d %d\n", hz[0], hz[1], hz[2], hz[3]);
    printf("zp   %d %d %d %d\n", zp[0], zp[1], zp[2], zp[3]);
    printf("pl   %d %d %d %d tgt=%u pl[tgt]=%d\n", pl[0], pl[1], pl[2], pl[3],
           tgt, pl[tgt]);
}

int main(int argc, char **argv)
{
    const char *mp;
    const char *ip;
    int isdump;
    long off = 0;
    long stride = 8;
    unsigned char *blob = NULL;
    unsigned char *fresh = NULL;
    long sz;
    FILE *f;
    unsigned short ctx[BP_CTX + 1];
    int w;

    if (argc < 3) {
        fprintf(stderr, "usage: bp_ref [dump] <model.act> <corpus.u16> [off] [stride]\n");
        return 1;
    }
    isdump = strcmp(argv[1], "dump") == 0;
    mp = argv[isdump ? 2 : 1];
    ip = argv[isdump ? 3 : 2];
    if (argc > (isdump ? 3 : 2) + 1)
        off = atol(argv[isdump ? 4 : 3]);
    if (argc > (isdump ? 4 : 3) + 1)
        stride = atol(argv[isdump ? 5 : 4]);

    f = fopen(mp, "rb");
    if (!f) {
        fprintf(stderr, "no model %s\n", mp);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    blob = malloc((size_t)sz);
    fresh = malloc((size_t)sz);
    if (!blob || !fresh || fread(blob, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "bad model read\n");
        return 1;
    }
    fclose(f);

    if (isdump) {
        struct arr a = split(blob);
        FILE *g = fopen(ip, "rb");

        if (!g) {
            fprintf(stderr, "no ids %s\n", ip);
            return 1;
        }
        if (fseek(g, off * 2, SEEK_SET) != 0 ||
            fread(ctx, 2, BP_CTX + 1, g) != BP_CTX + 1) {
            fprintf(stderr, "short read\n");
            return 1;
        }
        fclose(g);
        dump_math(&a, ctx, ctx[BP_CTX]);
        return 0;
    }

    for (w = 0; w < NW; w++) {
        FILE *g;
        long at = off + (long)w * stride;
        unsigned short tgt;
        int loss;

        g = fopen(ip, "rb");
        if (!g) {
            fprintf(stderr, "no ids %s\n", ip);
            return 1;
        }
        if (fseek(g, at * 2, SEEK_SET) != 0 ||
            fread(ctx, 2, BP_CTX + 1, g) != BP_CTX + 1) {
            fprintf(stderr, "short read at %ld\n", at);
            fclose(g);
            return 1;
        }
        fclose(g);
        tgt = ctx[BP_CTX];

        memcpy(fresh, blob, (size_t)sz);
        if (!bp_set(fresh, (mem_u32)sz)) {
            fprintf(stderr, "bp_set refused\n");
            return 1;
        }
        loss = bp_train_par(ctx, &tgt, 1);
        printf("ref %d %d\n", w, loss);
    }
    return 0;
}
