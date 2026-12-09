/*
 * 共享段 1：让一份数据过一遍行为核，核按自己的规则长。
 *
 * 语言这路的梯度进不了核（定点、Hebbian、不可导），能进的是“感受”：
 * 把数据分布写进 11 个外部通道，把这一轮的质量（nats）写进 error pressure，
 * 核照旧跑它的突触习惯化与读出 Hebbian。跑完只把段 1 写回主件，段 2 状态、
 * 段 4 语言专家、段 5 学习参数原样不动。
 *
 * 用法：
 *   share <主件.state> <语料.u16> <步数> <nats千分> <输出.state>
 * 例：
 *   share m.state part1.v16384.u16 20000 5700 m2.state
 *
 * nats 传千分位（5.700 → 5700），只用来压 error pressure 通道，不参与学习率。
 */
#include "../../src/kernel/common/memoria/memoria.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static mem_u32 le32(const unsigned char *p)
{
    return (mem_u32)p[0] | ((mem_u32)p[1] << 8) |
           ((mem_u32)p[2] << 16) | ((mem_u32)p[3] << 24);
}

/* 找段表里某个段的 payload 偏移与长度；找不到返回 0。 */
static int seg_find(const unsigned char *p, mem_u32 n, mem_u32 id,
                    mem_u32 *off, mem_u32 *len)
{
    mem_u32 bytes, secs, at = 32u, i;
    int found = 0;

    if (n < 40u || le32(p) != 0x4B50434Du)
        return 0;
    bytes = le32(p + 8);
    secs = le32(p + 24);
    if (bytes > n - 32u)
        return 0;
    for (i = 0; i < secs && at + 8u <= 32u + bytes; i++) {
        mem_u32 sid = le32(p + at);
        mem_u32 slen = le32(p + at + 4);

        if (sid == id) {
            *off = at + 8u;
            *len = slen;
            found = 1;
        }
        at += 8u + slen;
    }
    return found;
}

int main(int argc, char **argv)
{
    FILE *f;
    unsigned char *raw = NULL, *tmp = NULL;
    unsigned char *cor = NULL;
    long raw_sz = 0, cor_sz = 0;
    struct mem_input in;
    struct mem_report out;
    const struct mem_plasticity *pl;
    mem_u32 cap, step, nats, s1off = 0, s1len = 0, t1off = 0, t1len = 0;
    mem_u32 crc, bytes;
    int i, k;

    if (argc < 6) {
        fprintf(stderr, "用 share <主件> <语料.u16> <步数> <nats千分> <输出>\n");
        return 2;
    }

    f = fopen(argv[1], "rb");
    if (!f)
        return 1;
    fseek(f, 0, SEEK_END);
    raw_sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    raw = (unsigned char *)malloc((size_t)raw_sz);
    if (!raw || fread(raw, 1, (size_t)raw_sz, f) != (size_t)raw_sz) {
        fclose(f);
        return 1;
    }
    fclose(f);

    f = fopen(argv[2], "rb");
    if (!f)
        return 1;
    fseek(f, 0, SEEK_END);
    cor_sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    cor = (unsigned char *)malloc((size_t)cor_sz);
    if (!cor || fread(cor, 1, (size_t)cor_sz, f) != (size_t)cor_sz) {
        fclose(f);
        return 1;
    }
    fclose(f);

    step = (mem_u32)strtoul(argv[3], NULL, 10);
    nats = (mem_u32)strtoul(argv[4], NULL, 10);

    if (!seg_find(raw, (mem_u32)raw_sz, 1u, &s1off, &s1len)) {
        fprintf(stderr, "%s 没有段 1\n", argv[1]);
        return 1;
    }
    if (s1len != (mem_u32)sizeof(struct mem_weights)) {
        fprintf(stderr, "段 1 长度 %u 与核不对：应为 %u\n",
                s1len, (mem_u32)sizeof(struct mem_weights));
        return 1;
    }

    mem_init();
    if (mem_restore(raw, (mem_u32)raw_sz) != 0) {
        fprintf(stderr, "读不进 %s\n", argv[1]);
        return 1;
    }
    mem_plasticity_set(1u);

    memset(&in, 0, sizeof in);
    in.ch[11] = MEM_FX_ONE;   /* 偏置，恒 1 */
    /* error pressure 按 nats 千分压：5.7 nats 约 0.72。 */
    in.ch[9] = (mem_fx)((nats > 8000u ? 8000u : nats) * 8192u / 8000u);

    for (i = 0; (mem_u32)i < step; i++) {
        for (k = 0; k < 11; k++) {
            mem_u32 z = (mem_u32)i * 8u + (mem_u32)k * 2u;
            unsigned int id = 0;

            if (z + 2u <= (mem_u32)cor_sz / 2u)
                id = (unsigned int)cor[z * 2u] | ((unsigned int)cor[z * 2u + 1u] << 8);
            /* 词表 id 的低位摊到通道上，让核看见数据的分布。 */
            if (k < 10)
                in.ch[k] = (mem_fx)((id * (k + 3u) & 0xFFFFu) * 65536u / 65536u);
        }
        in.ch[9] = (mem_fx)((nats > 8000u ? 8000u : nats) * 8192u / 8000u);
        mem_step(&in, &out);
    }

    pl = mem_plasticity_get();
    fprintf(stderr, "share: steps=%u hebb=%u drift=%d novelty=%d\n",
            out.steps, pl->hebb_steps, (int)pl->drift, (int)pl->novelty);

    cap = mem_checkpoint_bytes();
    tmp = (unsigned char *)malloc(cap);
    if (!tmp || mem_checkpoint(tmp, cap) == 0u) {
        fprintf(stderr, "落不出检查点\n");
        return 1;
    }
    if (!seg_find(tmp, cap, 1u, &t1off, &t1len) || t1len != s1len) {
        fprintf(stderr, "检查点段 1 对不上\n");
        return 1;
    }

    /* 只把段 1 搬回去；其余段（2 状态、4 语言、5 学习参数）保持原样。 */
    memcpy(raw + s1off, tmp + t1off, (size_t)s1len);

    /*
     * 头里的 steps 不由 share 写：那是整份工件的训练进度，两路都在用它，
     * 谁能写谁就会把另一路的计数盖掉。核自己的步数在段 1 里，随段 1 一起
     * 搬回去了。这里只重算 CRC。
     */
    bytes = le32(raw + 8);
    crc = mem_crc32(raw + 32, bytes);
    memcpy(raw + 20, &crc, 4);

    f = fopen(argv[5], "wb");
    if (!f || fwrite(raw, 1, (size_t)raw_sz, f) != (size_t)raw_sz) {
        fprintf(stderr, "写不进 %s\n", argv[5]);
        if (f)
            fclose(f);
        return 1;
    }
    fclose(f);
    fprintf(stderr, "share: 段 1 已写回 %s（%ld 字节）\n", argv[5], raw_sz);
    return 0;
}
