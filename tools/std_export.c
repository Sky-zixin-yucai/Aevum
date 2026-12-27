/* 训练产物 → 导出目录：读 .state，导出 safetensors + config，再带分词器。
 * 用法：std_export <state> <outdir> [tokenizer 源目录]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lang.h"

int main(int argc, char **argv)
{
    const char *state = argc > 1 ? argv[1] : NULL;
    const char *dir = argc > 2 ? argv[2] : "build\\std_export";
    const char *tok = argc > 3 ? argv[3] : "dist\\corpus\\bpe50257";
    FILE *f;
    long n;
    unsigned char *buf;

    if (!state) {
        printf("usage: std_export <state> <outdir> [tokdir]\n");
        return 1;
    }

    f = fopen(state, "rb");
    if (!f) { printf("state open fail: %s\n", state); return 1; }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    buf = (unsigned char *)malloc((size_t)n);
    if (!buf) { fclose(f); printf("oom\n"); return 1; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        printf("state read fail\n");
        return 1;
    }
    fclose(f);

    bp_init();
    bp_set_std(1);
    fprintf(stderr, "state %ld B, bp_size %u B\n", n, bp_size());
    if (!bp_set(buf, (mem_u32)n)) {
        printf("state rejected (magic/size)\n");
        return 1;
    }
    free(buf);

    if (bpstd_export(dir) != 0) { printf("export fail\n"); return 1; }
    bpstd_copy_tok(dir, tok);
    printf("exported %ld B state -> %s\n", n, dir);
    return 0;
}
