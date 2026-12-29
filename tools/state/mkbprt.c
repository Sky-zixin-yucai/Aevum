/*
 * 一次性迁移：把盘上那份"直装权重"的主件，装进 BPRT 容器
 * （96 字节头 + 段表 + 六段：权重、状态、可塑性、词表、学习参数、思考环）。
 *
 * 跑一次就好。跑完主件就是新容器，driver 只认这一种，不再有第二条读法。
 * 旧件里的权重段原样搬进来；核网、状态、可塑性按初值起——那些本来就没
 * 在旧容器里，没有可搬的东西。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ring.h"
#include "lang.h"
#include "base_weights.h"

int main(int argc, char **argv)
{
    const char *path;
    FILE *f;
    long sz;
    unsigned char *src;
    unsigned char *buf;
    mem_u32 need;
    mem_u32 n;
    char tmp[600];

    if (argc < 2) {
        fprintf(stderr, "用法: mkbprt <主件.state>\n");
        return 2;
    }
    path = argv[1];
    f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "打不开 %s\n", path);
        return 2;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return 2;
    }
    sz = ftell(f);
    if (sz <= 0) {
        fclose(f);
        return 2;
    }
    rewind(f);
    src = (unsigned char *)malloc((size_t)sz);
    if (!src) {
        fclose(f);
        return 2;
    }
    if (fread(src, 1u, (size_t)sz, f) != (size_t)sz) {
        fprintf(stderr, "读不全 %s\n", path);
        fclose(f);
        free(src);
        return 2;
    }
    fclose(f);

    bp_forward_init_std();
    if (!bp_set(src, (mem_u32)sz)) {
        fprintf(stderr, "bp_set 拒绝：%s 不是能装的主件\n", path);
        free(src);
        return 3;
    }
    mem_init();

    need = mem_checkpoint_bytes();
    buf = (unsigned char *)malloc(need);
    if (!buf) {
        fprintf(stderr, "内存不够：要 %u B\n", (unsigned)need);
        free(src);
        return 4;
    }
    n = mem_checkpoint(buf, need);
    if (n != need) {
        fprintf(stderr, "打包失败：%u / %u B\n", (unsigned)n, (unsigned)need);
        free(buf);
        free(src);
        return 5;
    }

    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    f = fopen(tmp, "wb");
    if (!f || fwrite(buf, 1u, (size_t)n, f) != (size_t)n) {
        fprintf(stderr, "写不出 %s\n", tmp);
        if (f)
            fclose(f);
        free(buf);
        free(src);
        return 6;
    }
    fclose(f);
#ifdef _WIN32
    remove(path);
#endif
    if (rename(tmp, path) != 0) {
        fprintf(stderr, "改名失败：%s 未换\n", tmp);
        free(buf);
        free(src);
        return 7;
    }
    fprintf(stderr, "好了：%ld B 直装 -> %u B 容器（核网 + 六段）\n",
            sz, (unsigned)n);
    free(buf);
    free(src);
    return 0;
}
