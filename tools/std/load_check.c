/*
 * 只做一件事：读别人的 safetensors，标准层前向一次，把末位 logits 落成 float。
 *
 *   load_check <dir>            读 <dir>/model.safetensors，写 <dir>/logits_c.bin
 *   load_check <dir> <ctx.bin>  同上，但窗口从文件读（64 个 uint16）
 *
 * logits 走 bps_forward，未量化，方便和别人的 float 逐位比。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lang.h"

int main(int argc, char **argv)
{
    unsigned short ctx[BP_CTX];
    float *tmp;
    int i, got;
    const char *dir = argc > 1 ? argv[1] : "build\\hf_src";
    const char *ctxf = argc > 2 ? argv[2] : NULL;
    int base = argc > 3 ? atoi(argv[3]) : (int)BP_CTX - 1;
    FILE *f;
    char path[512];

    if (ctxf) {
        f = fopen(ctxf, "rb");
        if (!f) { printf("open fail %s\n", ctxf); return 1; }
        if (fread(ctx, sizeof(unsigned short), BP_CTX, f) != (size_t)BP_CTX) {
            printf("ctx short\n");
            fclose(f);
            return 1;
        }
        fclose(f);
    } else {
        for (i = 0; i < BP_CTX; i++)
            ctx[i] = (unsigned short)(((unsigned long)i * 37u + 11u) % 50000u);
        ctx[BP_CTX - 1] = 15496;
    }

    bp_init();
    bp_set_std(1);
    if (bp_std_load(dir) != 0) {
        printf("load fail\n");
        return 1;
    }

    tmp = (float *)malloc(sizeof(float) * (size_t)BP_OUT);
    if (!tmp) return 1;
    got = bps_forward(ctx, base, tmp, (int)BP_OUT);
    if (got != (int)BP_OUT) {
        printf("forward fail %d\n", got);
        free(tmp);
        return 1;
    }

    snprintf(path, sizeof(path), "%s/logits_c.bin", dir);
    f = fopen(path, "wb");
    if (!f) { printf("open fail\n"); free(tmp); return 1; }
    fwrite(tmp, sizeof(float), (size_t)BP_OUT, f);
    fclose(f);
    printf("wrote %s (%d floats), ctx[0]=%u ctx[%d]=%u\n",
           path, BP_OUT, ctx[0], BP_CTX - 1, ctx[BP_CTX - 1]);
    free(tmp);
    return 0;
}
