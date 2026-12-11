/*
 * 改主件段 5 里的语言学习率与退火除数。
 *
 *   setlearn <state> <lang_lr> <lang_lr_horizon>
 *
 * 段 5 是 mem_learn 结构（8 字节头 + 28 个 u32）。语言训练从它读学习率：
 * lr = lang_lr / (1 + step / horizon)，下限 lang_lr/16。step 一过 horizon 的
 * 几十倍，lr 就顶在下限上不动了——那时候每段只剩下微调，留出走平是必然的。
 * 这个工具只改这两个字段，别的字段与别的段一律不碰。
 *
 * 与 segput 一样走临时件 + 原子替换：驾驶每五秒整份重写同一个主件，
 * 直接原地改会被它的下一次写回盖掉。
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define MCPK_MAGIC 0x4B50434Du
#define LEARN_MAGIC 0x4D52504Cu

static uint32_t le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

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

/* 段 5 的字段序在 mem_learn.h 里：lang_lr 是第 26 个、horizon 是第 27 个。 */
#define F_LANG_LR 26
#define F_LANG_HOR 27

int main(int argc, char **argv)
{
    unsigned char *p;
    size_t sz = 0, off = 0, len = 0;
    uint32_t lr, hor, old_lr, old_hor, bytes, crc, got_lr, got_hor;
    char tmp[600];
    FILE *f;
    int try;

    if (argc != 4) {
        fprintf(stderr, "用法: setlearn <state> <lang_lr> <lang_lr_horizon>\n");
        return 2;
    }
    lr = (uint32_t)strtoul(argv[2], 0, 0);
    hor = (uint32_t)strtoul(argv[3], 0, 0);
    if (hor < 1u) {
        fprintf(stderr, "setlearn: horizon 不能是 0\n");
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (f == 0) {
        fprintf(stderr, "setlearn: 打不开 %s\n", argv[1]);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    sz = (size_t)ftell(f);
    rewind(f);
    p = (unsigned char *)malloc(sz);
    if (p == 0 || fread(p, 1, sz, f) != sz) {
        fclose(f);
        return 1;
    }
    fclose(f);

    if (le32(p) != MCPK_MAGIC) {
        fprintf(stderr, "setlearn: 不是 MCPK\n");
        return 1;
    }
    if (!seg_find(p, sz, 5u, &off, &len) || len < 8u + 112u) {
        fprintf(stderr, "setlearn: 没有段 5（学习参数）\n");
        return 1;
    }
    if (le32(p + off) != LEARN_MAGIC) {
        fprintf(stderr, "setlearn: 段 5 头不对\n");
        return 1;
    }
    old_lr = le32(p + off + 8u + F_LANG_LR * 4u);
    old_hor = le32(p + off + 8u + F_LANG_HOR * 4u);
    memcpy(p + off + 8u + F_LANG_LR * 4u, &lr, 4);
    memcpy(p + off + 8u + F_LANG_HOR * 4u, &hor, 4);

    bytes = le32(p + 8);
    crc = crc32_iso(p + 32, (size_t)bytes);
    memcpy(p + 20, &crc, 4);

    snprintf(tmp, sizeof tmp, "%s.setlearn", argv[1]);
    f = fopen(tmp, "wb");
    if (f == 0) {
        fprintf(stderr, "setlearn: 写不了临时件\n");
        return 1;
    }
    if (fwrite(p, 1, sz, f) != sz) {
        fclose(f);
        remove(tmp);
        return 1;
    }
    fclose(f);
    for (try = 0; try < 60; try++) {
        if (MoveFileExA(tmp, argv[1], MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            break;
        Sleep(250);
    }
    if (try == 60) {
        remove(tmp);
        fprintf(stderr, "setlearn: 目标一直占着，没换上去\n");
        return 1;
    }

    /* 读回确认：驾驶那一路可能刚好把旧的段 5 又写了一遍。 */
    f = fopen(argv[1], "rb");
    if (f == 0)
        return 1;
    fread(p, 1, sz, f);
    fclose(f);
    if (!seg_find(p, sz, 5u, &off, &len)) {
        fprintf(stderr, "setlearn: 写回后读不到段 5\n");
        return 1;
    }
    got_lr = le32(p + off + 8u + F_LANG_LR * 4u);
    got_hor = le32(p + off + 8u + F_LANG_HOR * 4u);
    if (got_lr != lr || got_hor != hor) {
        fprintf(stderr, "setlearn: 读回来是 %u/%u，不是刚写的 %u/%u（被别一路盖回去了）\n",
                got_lr, got_hor, lr, hor);
        return 1;
    }
    printf("setlearn: lang_lr %u -> %u, horizon %u -> %u, crc=%08x\n", old_lr, lr,
           old_hor, hor, crc);
    return 0;
}
