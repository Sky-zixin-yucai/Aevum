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

    /*
     * 新件自带段 5：一份能从零开始训的模型，学习参数也该是它自己的初值，
     * 不该先去旧件里借段 5 才训得动。数就是 mem_learn.h 里写的那份默认值
     * （行为核习惯化、读出头 Hebb、技能头策略/价值/门控/成熟度、语言学习率、
     * 环的账与采样），一个字节都不从别处拿。
     */
    {
        static const uint32_t lr_default[33] = {
            6554u, 32768u, 16u, 1311u, 262144u, 64u, 2048u, 61604u, 164u,
            1966u, 3000u, 6554u, 131072u, 58982u, 58982u, 196608u,
            3277u, 262144u, 983u, 32768u, 160u, 32u, 1u, 1u, 8192u, 8192u,
            /* 语言学习率用新格式写：0x80000000 标记 + log2(eta)*1000 + 2^20。
             * 起点放在 [3e-4, 3e-3]（人的灵敏度 0.1 到 1）这条带的中线上：
             * sqrt(3e-4*3e-3) = 9.4868e-4，编码 1038534（0x0FD8C6）。
             * 2026-12-14 实测：带的上限 3e-3 跑二十六万样本留出 10.8139 → 10.1670
             * 不炸，5e-3 第三段炸到 14.81；旧带 [1e-5,1e-4] 那一档 b2 恒为 1、
             * logit 跨度只有 0.117 nats，等于不学。 */
            0x800FD8C6u, 40000u, 16384u, 65536u, 30u, 65536u, 0u
        };
        /*
         * 段 1 要写成核与训练器都认的那种形状：16 字节子头（'WBK1' / 版本 /
         * 行为网字节 / 语言网字节），后面跟行为网、再跟语言网。新件没有行为网，
         * 行为段记 0，语言段就是 bp_size 那一整块。
         *
         * 以前这里把语言块直接铺进段 1，读侧找不到 'WBK1' 就只能当整段是语言网，
         * driver 干脆判成"没有可用的语言权重"，另起一份随机初值——同一份文件里
         * 训的和看的就是两张网了。
         */
        static const uint32_t wbk1 = 0x314B4257u, wver = 1u, wb = 0u;
        uint32_t learn_magic = 0x4D52504Cu, learn_len = 140u, id5 = 5u;
        uint32_t at = 56u + n;

        total = 32u + 8u + 16u + n + 8u + learn_len;
        out = (unsigned char *)calloc(1, total);
        if (!out)
            return 1;

        bytes = total - 32u;
        dim = (uint32_t)BP_EMB;
        len = 16u + n;
        secs = 1u;
        memcpy(out + 24, &secs, 4);
        memcpy(out + 32, &id, 4);
        memcpy(out + 36, &len, 4);
        memcpy(out + 40, &wbk1, 4);
        memcpy(out + 44, &wver, 4);
        memcpy(out + 48, &wb, 4);
        memcpy(out + 52, &n, 4);
        memcpy(out + 56, buf, n);
        memcpy(out + at, &id5, 4);
        memcpy(out + at + 4, &learn_len, 4);
        memcpy(out + at + 8, &learn_magic, 4);
        memcpy(out + at + 12, &learn_len, 4);
        memcpy(out + at + 16, lr_default, sizeof lr_default);
        secs = 2u;
    }
    memcpy(out, &magic, 4);
    memcpy(out + 4, &ver, 4);
    memcpy(out + 8, &bytes, 4);
    memcpy(out + 12, &dim, 4);
    memcpy(out + 16, &steps, 4);
    memcpy(out + 24, &secs, 4);
    memcpy(out + 28, &flags, 4);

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
