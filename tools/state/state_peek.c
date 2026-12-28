/*
 * 只验证一件事：bp_set 吃不吃这份容器。
 *
 *   state_peek <file.state>
 *
 * 打印头字段、bp_set 的返回值、以及权重段头几个 float（用来确认不是全零）。
 * 不做前向、不训练，所以跟 12M 拓扑无关，跨档也不会崩。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lang.h"

static unsigned get32(const unsigned char *p) { unsigned v; memcpy(&v, p, 4); return v; }

int main(int argc, char **argv)
{
    FILE *f;
    long n;
    unsigned char *b;
    mem_u32 need;
    int r;

    if (argc < 2) { fprintf(stderr, "usage: state_peek <file.state>\n"); return 1; }
    f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 1; }
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = (unsigned char *)malloc((size_t)n);
    if (!b) { fclose(f); return 1; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return 1; }
    fclose(f);

    if (n >= 96) {
        char tag[17];
        memcpy(tag, b + 80, 16);
        tag[16] = 0;
        printf("file      %ld B\n", n);
        printf("magic     0x%08X\n", get32(b + 0));
        printf("ver       %u\n", get32(b + 4));
        printf("bytes     %u\n", get32(b + 8));
        printf("crc       0x%08X\n", get32(b + 12));
        printf("vocab/emb %u/%u  hid/layer/head %u/%u/%u  ctx/ff %u/%u\n",
               get32(b + 24), get32(b + 28), get32(b + 32), get32(b + 36),
               get32(b + 40), get32(b + 44), get32(b + 48));
        printf("wbytes    %u\n", get32(b + 60));
        printf("matbytes  %u  segn %u\n", get32(b + 72), get32(b + 76));
        printf("tag       [%s]\n", tag);
    }

    bp_init();
    bp_set_std(1);
    need = bp_size();
    printf("bp_size   %u\n", need);

    r = bp_set(b, (mem_u32)n);
    printf("bp_set    %d  (%s)\n", r, r ? "接受" : "拒绝");

    if (r && n > (long)(96 + 12 + 16)) {
        float w[4];
        memcpy(w, b + 96 + 12, sizeof w);
        printf("wte[0..3] %.6f %.6f %.6f %.6f\n", w[0], w[1], w[2], w[3]);
    }

    free(b);
    return r ? 0 : 2;
}
