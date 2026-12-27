/*
 * 标准层的 CPU 训练循环。
 *
 * 复用 lang.c 里同一份标准层（bps_run / bps_back / bps_apply），不另写模型：
 * 读 .state 或随机起、按窗取语料、逐窗整窗算损失、SGD 一步、定期落盘。
 *
 *   std_train <state|-> <corpus.u16> <steps> <lr> [clip] [save_every] [out]
 *
 * 这里的用途是把链路跑通并看损失降不降；GPU 那条腿还没接，先不假装它快。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "lang.h"

static unsigned int g_rng = 20261227u;

static unsigned int rnd(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return g_rng >> 8;
}

static unsigned char *slurp(const char *p, long *pn)
{
    FILE *f = fopen(p, "rb");
    unsigned char *b;
    long n;

    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    n = ftell(f);
    if (n <= 0) { fclose(f); return NULL; }
    rewind(f);
    b = (unsigned char *)malloc((size_t)n);
    if (!b) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    fclose(f);
    *pn = n;
    return b;
}

int main(int argc, char **argv)
{
    const char *state = argc > 1 ? argv[1] : "-";
    const char *corpus = argc > 2 ? argv[2] : NULL;
    long steps = argc > 3 ? atol(argv[3]) : 200;
    double lr = argc > 4 ? atof(argv[4]) : 0.01;
    double clip = argc > 5 ? atof(argv[5]) : 1.0;
    long save_every = argc > 6 ? atol(argv[6]) : 0;
    const char *out = argc > 7 ? argv[7] : "std_out";
    unsigned short ctx[BP_CTX];
    FILE *fp;
    long ntok, i;
    double acc = 0.0;
    int seen = 0;

    if (!corpus) {
        fprintf(stderr, "usage: std_train <state|-> <corpus.u16> <steps> <lr> [clip] [save_every] [out]\n");
        return 1;
    }

    bp_init();
    bp_set_std(1);

    if (strcmp(state, "-") != 0) {
        long n = 0;
        unsigned char *b = slurp(state, &n);

        if (!b) { fprintf(stderr, "cannot read state %s\n", state); return 1; }
        if (!bp_set(b, (mem_u32)n)) {
            fprintf(stderr, "state rejected (%ld bytes): 只认新档（BP_MAGIC6）\n", n);
            free(b);
            return 1;
        }
        free(b);
        printf("loaded %s (%ld bytes)\n", state, n);
    } else {
        printf("fresh init\n");
    }

    fp = fopen(corpus, "rb");
    if (!fp) { fprintf(stderr, "cannot read corpus\n"); return 1; }
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return 1; }
    ntok = ftell(fp) / 2;
    if (ntok <= BP_CTX) { fclose(fp); return 1; }

    for (i = 0; i < steps; i++) {
        long off = (long)(rnd() % (unsigned)(ntok - BP_CTX));
        double loss;

        if (fseek(fp, off * 2, SEEK_SET) != 0) break;
        if (fread(ctx, sizeof(unsigned short), BP_CTX, fp) != (size_t)BP_CTX) break;

        bps_grad_zero();
        loss = bps_back_step(ctx, BP_CTX - 1, ctx[BP_CTX - 1], 1);
        (void)bps_apply(lr, clip);

        acc += loss;
        seen++;
        if ((i + 1) % 20 == 0 || i == 0) {
            printf("step %ld  loss %.6f  lr %.5f\n", i + 1, acc / (double)seen, lr);
            acc = 0.0;
            seen = 0;
        }
        if (save_every > 0 && (i + 1) % save_every == 0) {
            unsigned n = bp_size();
            unsigned char *b = (unsigned char *)calloc(1, n);
            char name[512];

            if (!b) break;
            if (bp_get(b, n) == n) {
                FILE *o;

                snprintf(name, sizeof(name), "%s_%05ld.state", out, i + 1);
                o = fopen(name, "wb");
                if (o) { fwrite(b, 1, n, o); fclose(o); printf("saved %s (%u)\n", name, n); }
            }
            free(b);
        }
    }
    fclose(fp);

    if (save_every <= 0) {
        unsigned n = bp_size();
        unsigned char *b = (unsigned char *)calloc(1, n);

        if (b && bp_get(b, n) == n) {
            char name[512];
            FILE *o;

            snprintf(name, sizeof(name), "%s.state", out);
            o = fopen(name, "wb");
            if (o) { fwrite(b, 1, n, o); fclose(o); printf("saved %s (%u)\n", name, n); }
        }
        free(b);
    }
    return 0;
}
