/* 往返实测：前向 → 导出 → 读回 → 再前向，比两次 logits。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lang.h"

int main(int argc, char **argv)
{
    unsigned short ctx[BP_CTX];
    const mem_fx *p;
    mem_fx *a, *b;
    float *tmp;
    int i, maxd = 0, ndiff = 0;
    const char *dir = argc > 1 ? argv[1] : "build\\std_model";
    const char *tokdir = argc > 2 ? argv[2] : "dist\\corpus\\bpe50257";
    FILE *f;

    for (i = 0; i < BP_CTX; i++)
        ctx[i] = (unsigned short)(((unsigned long)i * 37u + 11u) % 50000u);
    ctx[BP_CTX - 1] = 15496;

    bp_init();

    /* 第一次：随机构造的标准层 */
    p = bp_forward(ctx);
    a = (mem_fx *)malloc(sizeof(mem_fx) * BP_OUT);
    memcpy(a, p, sizeof(mem_fx) * BP_OUT);

    if (bpstd_export(dir) != 0) {
        printf("export fail\n");
        return 1;
    }
    bpstd_copy_tok(dir, tokdir);

    /* 读回来，覆盖同一批数组 */
    if (bp_std_load(dir) != 0) {
        printf("load fail\n");
        return 1;
    }
    p = bp_forward(ctx);
    b = (mem_fx *)malloc(sizeof(mem_fx) * BP_OUT);
    memcpy(b, p, sizeof(mem_fx) * BP_OUT);

    for (i = 0; i < BP_OUT; i++) {
        int d = a[i] - b[i];
        if (d < 0) d = -d;
        if (d) ndiff++;
        if (d > maxd) maxd = d;
    }
    printf("roundtrip: ndiff=%d maxdiff=%d (Q20, 1 = 9.5e-07)\n", ndiff, maxd);

    tmp = (float *)malloc(sizeof(float) * BP_OUT);
    for (i = 0; i < BP_OUT; i++)
        tmp[i] = (float)((double)b[i] / 1048576.0);
    f = fopen("build\\std_model\\logits_c.bin", "wb");
    if (!f) { printf("logits open fail\n"); return 1; }
    fwrite(tmp, sizeof(float), BP_OUT, f);
    fclose(f);

    printf("ctx[0]=%u ctx[63]=%u done\n", ctx[0], ctx[BP_CTX - 1]);
    return 0;
}
