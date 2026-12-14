/*
 * langput：把一份训练产物里的"语言块"换进主件的段 1。
 *
 *   langput <主件 .state> <训练产物 .state>
 *
 * 为什么需要它：train12m 落盘的是自己那份副本（ckpt_*.state），主件是核和
 * 浏览器在读的那一份。不换回去，训一小时页面也不动——"看个寂寞"。
 *
 * 只动段 1 里 16+wbytes 之后那 lbytes 字节（语言网），行为网、段 2/3/4/5/6
 * 一个字节都不碰；换完重算 MCPK 的 CRC，再原子改名，读侧不会读到半份。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#define MCPK_MAGIC 0x4B50434Du
#define WBLK_MAGIC 0x314B4257u

static uint32_t le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t crc32_mcpk(const unsigned char *p, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    uint32_t i;
    int b;

    for (i = 0; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (b = 0; b < 8; b++)
            crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
    }
    return ~crc;
}

static unsigned char *slurp(const char *path, long *out_sz)
{
    FILE *f = fopen(path, "rb");
    long n;
    unsigned char *p;

    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 256L * 1024 * 1024) {
        fclose(f);
        return NULL;
    }
    p = (unsigned char *)malloc((size_t)n);
    if (!p || fread(p, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(p);
        return NULL;
    }
    fclose(f);
    *out_sz = n;
    return p;
}

/* 找段 1 的负载起点与长度；找不到返回 0。 */
static int seg1(const unsigned char *p, long n, uint32_t *off, uint32_t *len)
{
    uint32_t bytes, secs, at = 32u, i;
    int found = 0;

    if (n < 40 || le32(p) != MCPK_MAGIC)
        return 0;
    bytes = le32(p + 8);
    secs = le32(p + 24);
    if ((long)bytes > n - 32 || secs > 16u)
        return 0;
    for (i = 0; i < secs && at + 8u <= 32u + bytes; i++) {
        uint32_t id = le32(p + at);
        uint32_t sl = le32(p + at + 4);

        if (id == 1u) {
            *off = at + 8u;
            *len = sl;
            found = 1;
        }
        at += 8u + sl;
    }
    return found;
}

int main(int argc, char **argv)
{
    long tsz = 0, ssz = 0;
    unsigned char *t, *s;
    uint32_t toff = 0, tlen = 0, soff = 0, slen = 0;
    uint32_t twb, tlb, swb, slb;
    uint32_t bytes, crc, tstep, sstep;
    char tmp[600];
    FILE *f;

    if (argc < 3) {
        fprintf(stderr, "usage: langput <main.state> <trained.state>\n");
        return 2;
    }
    t = slurp(argv[1], &tsz);
    s = slurp(argv[2], &ssz);
    if (!t || !s) {
        fprintf(stderr, "langput: 读不进 %s\n", t ? argv[2] : argv[1]);
        return 2;
    }
    if (!seg1(t, tsz, &toff, &tlen) || !seg1(s, ssz, &soff, &slen)) {
        fprintf(stderr, "langput: 两边都得有段 1\n");
        return 2;
    }
    if (tlen < 16u || slen < 16u ||
        le32(t + toff) != WBLK_MAGIC || le32(s + soff) != WBLK_MAGIC) {
        fprintf(stderr, "langput: 段 1 不是 'WBK1' 子头，不换\n");
        return 2;
    }
    twb = le32(t + toff + 8);
    tlb = le32(t + toff + 12);
    swb = le32(s + soff + 8);
    slb = le32(s + soff + 12);
    /*
     * 只要求语言块长度一致，不要求行为网长度一致：新造件的段 1 里可能还没有
     * 行为网（wb=0），而核落盘时会把它的行为网补进去（wb=462124），两边
     * wb 不同但语言块是同一块 76004304 字节。以前按 wb+lb 一起比，碰到
     * "新件 → 核写过一次" 的文件就永远换不进去，训练进度只能在 run 目录里打转。
     */
    if (tlb != slb) {
        fprintf(stderr, "langput: 语言块形状不一样（主件 %u，产物 %u），不换\n",
                tlb, slb);
        return 2;
    }
    if (16u + twb + tlb > tlen || 16u + swb + slb > slen) {
        fprintf(stderr, "langput: 段长度装不下这两块，不换\n");
        return 2;
    }

    memcpy(t + toff + 16u + twb, s + soff + 16u + swb, (size_t)tlb);

    /* 累计步数取大：核那边和训练那边都在推进这一格。 */
    tstep = le32(t + 16);
    sstep = le32(s + 16);
    if (sstep > tstep) {
        memcpy(t + 16, &sstep, 4);
        tstep = sstep;
    }
    /* 语言块自己的步数（BP_MAGIC5 之后那 4 字节）也跟着产物走，已在 memcpy 里。 */
    bytes = le32(t + 8);
    crc = crc32_mcpk(t + 32, bytes);
    memcpy(t + 20, &crc, 4);

    snprintf(tmp, sizeof tmp, "%s.tmp", argv[1]);
    f = fopen(tmp, "wb");
    if (!f || fwrite(t, 1, (size_t)tsz, f) != (size_t)tsz) {
        if (f)
            fclose(f);
        fprintf(stderr, "langput: 写不进 %s.tmp\n", argv[1]);
        return 1;
    }
    fclose(f);
#ifdef _WIN32
    if (!MoveFileExA(tmp, argv[1], MOVEFILE_REPLACE_EXISTING)) {
        fprintf(stderr, "langput: 改名失败\n");
        return 1;
    }
#else
    if (rename(tmp, argv[1]) != 0) {
        fprintf(stderr, "langput: 改名失败\n");
        return 1;
    }
#endif
    printf("langput: 语言块 %u B 已换进 %s，步数 %u\n", tlb, argv[1], tstep);
    return 0;
}
