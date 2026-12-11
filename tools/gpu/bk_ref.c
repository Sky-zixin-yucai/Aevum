/*
 * CPU 侧的梯度真值。
 *
 * 不新增接口：把 bp.c 直接编进来，对同一个窗口走一次
 * pp_put → pp_run → pp_grad → pp_back，然后把块内那十一本账各自求和。
 * GPU 侧的 `train grad` 打的就是这十一项，数字对上说明反向搬过去没走样。
 *
 *   bk_ref <model.act> <corpus.u16> [起始字偏移]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lang.c"

int main(int argc, char **argv)
{
    FILE *f;
    long sz;
    unsigned char *blob;
    FILE *g;
    unsigned short ctx[BP_CTX + 1];
    long off = 0;
    mem_i64 v[11];
    unsigned int i;
    int q;
    int loss;
    double lp;

    if (argc < 3) {
        fprintf(stderr, "usage: bk_ref <model.act> <corpus.u16> [off]\n");
        return 1;
    }
    if (argc > 3)
        off = atol(argv[3]);

    f = fopen(argv[1], "rb");
    if (!f) {
        fprintf(stderr, "no model\n");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    blob = (unsigned char *)malloc((size_t)sz);
    if (!blob || fread(blob, 1, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "bad model read\n");
        return 1;
    }
    fclose(f);
    if (!bp_set(blob, (mem_u32)sz)) {
        fprintf(stderr, "bp_set refused\n");
        return 1;
    }

    g = fopen(argv[2], "rb");
    if (!g) {
        fprintf(stderr, "no ids\n");
        return 1;
    }
    if (fseek(g, off * 2, SEEK_SET) != 0 ||
        fread(ctx, 2, BP_CTX + 1, g) != BP_CTX + 1) {
        fprintf(stderr, "short read\n");
        return 1;
    }
    fclose(g);

    pp_put(ctx);
    pp_run();
    {
        mem_fx dlog[BP_OUT];

        loss = pp_grad(ctx[BP_CTX], dlog, &lp);
        pp_back(dlog);
    }

    for (q = 0; q < 11; q++)
        v[q] = 0;
    for (i = 0; i < (unsigned int)(BP_OUT * BP_EMB); i++)
        v[0] += pbpge[i];
    for (i = 0; i < (unsigned int)(BP_HID * BP_IN); i++)
        v[1] += pbpg1[i];
    for (i = 0; i < (unsigned int)(BP_HID * BP_EMB); i++)
        v[2] += pbpgs[i];
    for (i = 0; i < (unsigned int)(BP_HID * BP_L2W); i++)
        v[3] += pbpg2w[i];
    for (i = 0; i < (unsigned int)BP_HID; i++) {
        v[4] += pbpga1[i];
        v[9] += pbcgcs[i];
    }
    for (i = 0; i < (unsigned int)BP_OUT; i++)
        v[5] += pbpga2[i];
    for (i = 0; i < (unsigned int)(BP_HID * BP_IN); i++)
        v[6] += pbcgcf[i];
    for (i = 0; i < (unsigned int)(BP_HID * BPCV_N * BPCV_W * BP_EMB); i++)
        v[7] += pbcgck[i];
    for (i = 0; i < (unsigned int)(BP_HID * BPCV_N); i++)
        v[8] += pbcgcn[i];
    for (i = 0; i < (unsigned int)(BP_CTX * BP_EMB); i++)
        v[10] += pbpgpos[i];

    for (q = 0; q < 11; q++)
        printf("chk %d %lld\n", q, (long long)v[q]);
    printf("loss first=%d\n", loss);
    return 0;
}
