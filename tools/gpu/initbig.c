/*
 * 按当前编译宽度，造一份全新的语言权重起点，落成单段 .state。
 *
 *   initbig <out.state> [steps]
 *
 * 权重内容来自 bp_init 的随机初值，不继承任何旧件——尺寸换了就接不上，
 * 这也正是"结构对齐、能力另起"该有的写法。段号仍是 1，与 12M 那份同规则。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lang.h"

static uint32_t crc32v(const unsigned char *p, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFu, i;
    int b;

    for (i = 0; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (b = 0; b < 8; b++)
            crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
    }
    return ~crc;
}

int main(int argc, char **argv)
{
    uint32_t n, got, total, magic = 0x4B50434Du, ver = 5u, bytes, dim;
    uint32_t steps = 0u, secs = 1u, flags = 0u, id = 1u, crc, len;
    unsigned char *buf, *out;
    FILE *f;

    if (argc < 2) {
        fprintf(stderr, "用法: initbig <out.state> [steps]\n");
        return 1;
    }
    if (argc > 2)
        steps = (uint32_t)strtoul(argv[2], NULL, 10);

    bp_init();
    n = bp_size();
    buf = (unsigned char *)malloc(n ? n : 1u);
    if (!buf) {
        fprintf(stderr, "内存不够: %u\n", n);
        return 1;
    }
    got = bp_get(buf, n);
    if (got != n) {
        fprintf(stderr, "导出不完整: %u/%u\n", got, n);
        return 1;
    }

    total = 32u + 8u + n;
    out = (unsigned char *)calloc(1, total);
    if (!out)
        return 1;

    bytes = n;
    dim = (uint32_t)BP_EMB;
    len = n;
    memcpy(out, &magic, 4);
    memcpy(out + 4, &ver, 4);
    memcpy(out + 8, &bytes, 4);
    memcpy(out + 12, &dim, 4);
    memcpy(out + 16, &steps, 4);
    memcpy(out + 24, &secs, 4);
    memcpy(out + 28, &flags, 4);
    memcpy(out + 32, &id, 4);
    memcpy(out + 36, &len, 4);
    memcpy(out + 40, buf, n);

    crc = crc32v(out + 32, total - 32u);
    memcpy(out + 20, &crc, 4);

    f = fopen(argv[1], "wb");
    if (!f) {
        fprintf(stderr, "写不开 %s\n", argv[1]);
        return 1;
    }
    if (fwrite(out, 1, total, f) != total) {
        fclose(f);
        fprintf(stderr, "写入不完整\n");
        return 1;
    }
    fclose(f);

    printf("参数   = %u\n", n);
    printf("维     = %u\n", dim);
    printf("词表   = %d\n", (int)BP_VOCAB);
    printf("文件   = %u 字节\n", total);
    printf("crc    = %08x\n", (unsigned)crc);
    return 0;
}
