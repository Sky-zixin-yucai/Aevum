/*
 * 旁路取出 bp.c 并行前向的中间量：直接包含 bp.c 源码，用它的静态函数，
 * 不新增也不改动任何接口。目的是把"GPU 对不上 CPU"这件事缩到具体一层。
 *
 *   pp_probe <model.act> <corpus.u16> [off]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BONE (1 << 20)
#include "../../src/kernel/common/skill/bp.c"

int main(int argc, char **argv)
{
    FILE *f;
    FILE *g;
    long sz;
    long off = 0;
    unsigned char *blob;
    unsigned short ctx[BP_CTX + 1];
    mem_fx dlog[BP_OUT];
    double lp = 0.0;
    int loss;
    int i;

    if (argc < 3)
        return 1;
    if (argc > 3)
        off = atol(argv[3]);
    f = fopen(argv[1], "rb");
    if (!f)
        return 1;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    blob = malloc((size_t)sz);
    if (!blob || fread(blob, 1, (size_t)sz, f) != (size_t)sz)
        return 1;
    fclose(f);
    if (!bp_set(blob, (mem_u32)sz)) {
        fprintf(stderr, "bp_set refused\n");
        return 1;
    }
    g = fopen(argv[2], "rb");
    if (!g)
        return 1;
    if (fseek(g, off * 2, SEEK_SET) != 0 ||
        fread(ctx, 2, BP_CTX + 1, g) != BP_CTX + 1)
        return 1;
    fclose(g);

    pp_put(ctx);
    pp_run();
    loss = pp_grad(ctx[BP_CTX], dlog, &lp);

    printf("px   %d %d %d %d\n", pbpx[0], pbpx[1], pbpx[2], pbpx[3]);
    printf("cfd  %d %d %d %d\n", pbpcfd[0], pbpcfd[1], pbpcfd[2], pbpcfd[3]);
    printf("a1   %d %d %d %d\n", pba1[0], pba1[1], pba1[2], pba1[3]);
    printf("hz   %d %d %d %d\n", pbph[0], pbph[1], pbph[2], pbph[3]);
    printf("zp   %d %d %d %d\n", pbpzp[0], pbpzp[1], pbpzp[2], pbpzp[3]);
    printf("pl   %d %d %d %d tgt=%u pl[tgt]=%d\n", pbpl[0], pbpl[1], pbpl[2],
           pbpl[3], (unsigned int)ctx[BP_CTX], pbpl[ctx[BP_CTX]]);
    for (i = 0; i < 6; i++)
        (void)i;
    printf("loss %d lp=%.4f\n", loss, lp);
    {
        double mx = -1e30;
        double sum = 0.0;
        double bits;

        for (i = 0; i < BP_OUT; i++) {
            double v = pbpl[i] / (double)BONE;

            if (v > mx)
                mx = v;
        }
        for (i = 0; i < BP_OUT; i++)
            sum += exp(pbpl[i] / (double)BONE - mx);
        bits = (mx + log(sum) - pbpl[ctx[BP_CTX]] / (double)BONE) / 0.6931471805599453;
        printf("mx %.6f sum %.6f bits %.4f\n", mx, sum, bits);
    }
    return 0;
}
