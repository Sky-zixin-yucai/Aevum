/*
 * 段级装回：把一个 .state 里的某一段 payload 覆盖进另一份 .state，别的段一律不碰。
 *
 *   segput <源.state> <目标.state> <段号>
 *
 * 存在的理由：语言训练在副本上训段 4，训完要装回主件；而小车同时在主件里
 * 在线改段 1/2/3。整份覆盖会把小车这一段的进展清掉，所以装回只能按段来。
 * 覆盖后重算目标件的头 CRC，并把头里的 steps 取成"原值 / 源件 / 段 4 步数"
 * 的最大值——两路都写这一格，取大才不会把对方的计数盖回去。
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define MCPK_MAGIC 0x4B50434Du
#define BPRR_MAGIC 0x52525042u

static uint32_t le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* CRC-32/ISO-HDLC，多项式 0xEDB88320，与 memoria.c 里那份一致。 */
static uint32_t crc32_iso(const unsigned char *p, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    int k;

    for (i = 0; i < n; i++) {
        crc ^= p[i];
        for (k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return ~crc;
}

static int seg_find(const unsigned char *p, size_t sz, uint32_t want, size_t *off,
                    size_t *len)
{
    uint32_t bytes, secs, at = 32u, i;

    if (sz < 40u)
        return 0;
    bytes = le32(p + 8);
    secs = le32(p + 24);
    if (bytes > sz - 32u || secs > 16u)
        return 0;
    for (i = 0; i < secs; i++) {
        uint32_t id, n;

        if ((size_t)at + 8u > 32u + (size_t)bytes)
            return 0;
        id = le32(p + at);
        n = le32(p + at + 4u);
        if (id == want) {
            if ((size_t)n > sz - ((size_t)at + 8u))
                return 0;
            *off = (size_t)at + 8u;
            *len = (size_t)n;
            return 1;
        }
        at += 8u + n;
    }
    return 0;
}

static unsigned char *slurp(const char *path, size_t *sz)
{
    FILE *f = fopen(path, "rb");
    long n;
    unsigned char *p;

    if (f == 0) {
        fprintf(stderr, "segput: 打不开 %s\n", path);
        return 0;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0) {
        fclose(f);
        return 0;
    }
    rewind(f);
    p = (unsigned char *)malloc((size_t)n);
    if (p == 0 || fread(p, 1, (size_t)n, f) != (size_t)n) {
        free(p);
        fclose(f);
        return 0;
    }
    fclose(f);
    *sz = (size_t)n;
    return p;
}

int main(int argc, char **argv)
{
    unsigned char *src, *dst;
    size_t ssz = 0, dsz = 0, soff = 0, slen = 0, doff = 0, dlen = 0;
    uint32_t id, steps, head, own, bytes, crc;
    FILE *f;

    if (argc != 4) {
        fprintf(stderr, "用法: segput <源.state> <目标.state> <段号>\n");
        return 2;
    }
    id = (uint32_t)strtoul(argv[3], 0, 0);
    src = slurp(argv[1], &ssz);
    dst = slurp(argv[2], &dsz);
    if (src == 0 || dst == 0)
        return 1;
    if (le32(src) != MCPK_MAGIC || le32(dst) != MCPK_MAGIC) {
        fprintf(stderr, "segput: 两份都得是 MCPK\n");
        return 1;
    }
    if (!seg_find(src, ssz, id, &soff, &slen) || !seg_find(dst, dsz, id, &doff, &dlen)) {
        fprintf(stderr, "segput: 段 %u 只在其中一份里有\n", id);
        return 1;
    }
    if (slen != dlen) {
        fprintf(stderr, "segput: 段 %u 长度对不上（%u vs %u），不写\n", id, (unsigned)slen,
                (unsigned)dlen);
        return 1;
    }
    memcpy(dst + doff, src + soff, slen);

    /* steps 取最大：原值、源件头值、源件段 4 自己的步数。 */
    head = le32(dst + 16);
    steps = le32(src + 16);
    if (steps > head)
        head = steps;
    own = 0u;
    if (id == 4u && slen >= 8u && le32(src + soff) == BPRR_MAGIC)
        own = le32(src + soff + 4u);
    if (own > head)
        head = own;
    memcpy(dst + 16, &head, 4);

    bytes = le32(dst + 8);
    if (bytes > dsz - 32u) {
        fprintf(stderr, "segput: 目标件长度字段不成立，不写\n");
        return 1;
    }
    crc = crc32_iso(dst + 32, (size_t)bytes);
    memcpy(dst + 20, &crc, 4);

    /*
     * 写临时件再原子替换：驾驶那边每五秒整份重写同一个文件，直接 fopen "wb"
     * 进去写会被它的下一次重写盖掉，也可能写到一半被它截断。替换失败就等，
     * 等它写完这一拍再换。
     */
    {
        char tmp[600];
        int try;
        const int tries = 60;

        snprintf(tmp, sizeof tmp, "%s.segput", argv[2]);
        f = fopen(tmp, "wb");
        if (f == 0) {
            fprintf(stderr, "segput: 写不了临时件 %s\n", tmp);
            return 1;
        }
        if (fwrite(dst, 1, dsz, f) != dsz) {
            fclose(f);
            remove(tmp);
            fprintf(stderr, "segput: 写回短了\n");
            return 1;
        }
        fclose(f);
        for (try = 0; try < tries; try++) {
            if (MoveFileExA(tmp, argv[2], MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                break;
            Sleep(250);
        }
        if (try == tries) {
            remove(tmp);
            fprintf(stderr, "segput: 目标一直占着，%d 次都没换上去\n", tries);
            return 1;
        }
    }
    printf("segput: 段 %u 装回 %u B，steps=%u crc=%08x\n", id, (unsigned)slen, head, crc);
    return 0;
}
