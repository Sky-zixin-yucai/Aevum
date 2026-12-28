/*
 * 把别人的 safetensors 直接收成我们的 .state（单向：进口）。
 *
 *   std_import <srcdir> <out.state>
 *
 * srcdir 里要有 model.safetensors；读进来后按当前形状宏落盘，
 * 之后 std_train / std_say 就都能吃这份 .state。
 */
#include <stdio.h>
#include <stdlib.h>
#include "lang.h"

int main(int argc, char **argv)
{
    unsigned char *z;
    mem_u32 need, got;
    FILE *f;

    if (argc < 3) {
        fprintf(stderr, "usage: std_import <srcdir> <out.state>\n");
        return 1;
    }

    bp_init();
    bp_set_std(1);
    if (bp_std_load(argv[1]) != 0) {
        fprintf(stderr, "load fail %s\n", argv[1]);
        return 1;
    }

    need = bp_size();
    z = (unsigned char *)malloc(need);
    if (!z) return 1;
    got = bp_get(z, need);
    if (!got) {
        fprintf(stderr, "save fail\n");
        free(z);
        return 1;
    }

    f = fopen(argv[2], "wb");
    if (!f) { fprintf(stderr, "open fail %s\n", argv[2]); free(z); return 1; }
    fwrite(z, 1, got, f);
    fclose(f);
    free(z);
    printf("wrote %s (%lu bytes)\n", argv[2], (unsigned long)got);
    return 0;
}
