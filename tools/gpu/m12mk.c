/*
 * 12M 行为模型的落盘：与小车同一套规则。
 *
 * 小车那一族是 forest.state（MCPK 二进制，行为核的权重/状态/可塑性三段）
 * 加 forest.state.act/.rig/.v/.w（纯文本旁注）。二进制主件用 .state，不用
 * .act；.act 是动作头那串文本定点。
 *
 * 12M 是一个行为模型，文本与驾驶是它的两种能力，不是两个模型。所以落盘
 * 也只该是一个 .state：
 *   段 1 WEIGHTS   行为核权重（从 forest.state 原样继承，驾驶那条线）
 *   段 2 STATUS    行为核工作记忆与相位（原样继承）
 *   段 3 PLASTIC   可塑性账（原样继承）
 *   段 4 LANG      语言头 13 张表（BPRR 自带头 + 步数），文本能力
 *   段 5 LEARN     学习参数（LPRM，26 个 32 位字段，两种能力共用）
 *
 * 段号是全族唯一的：段 4 一直是语言头，学习参数排在它后面，免得同一个
 * 号在两个写件的地方各指一样东西。
 *
 * MCPK 的读侧对未知段是跳过的，所以老的固件读这个文件仍然只认前三段，
 * 行为核照旧；新的读侧多认一段语言头。
 *
 * 头 32 字节：magic/version/bytes/dim/steps/crc/sections/flags，CRC 覆盖
 * 头之后全部负载，与 memoria.c 的 mem_crc32 同一个多项式。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
/* 段 5 的字段顺序只在 mem_learn.h 里写一遍，这里按偏移取，不抄第二份。 */
#include "base_learn.h"

#define MCPK 0x4B50434Du

static uint32_t crc32(const unsigned char *p, uint32_t len)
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

/* 小端读 32 位：MCPK 头与段表都是这个字节序。 */
static uint32_t le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static unsigned char *slurp(const char *p, long *n)
{
    FILE *f = fopen(p, "rb");
    unsigned char *b;
    if (!f) return 0;
    fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
    b = (unsigned char *)malloc((size_t)*n);
    if (!b) { fclose(f); return 0; }
    if (fread(b, 1, (size_t)*n, f) != (size_t)*n) { fclose(f); free(b); return 0; }
    fclose(f);
    return b;
}

/* 单独一份 .state：头 + 一个 WEIGHTS 段。给"另一个器官"用——
   行为核与语言头各自一份主件，后缀都是 .state，段 1 都是权重。
   头里的 dim 是这个器官自己的维度：行为核 16，语言头 128。以前这里写死
   16，读侧拿它去对维度会把语言件当成尺寸不对的东西丢掉。 */
static int mk_one(const unsigned char *pay, uint32_t n, const char *outp, uint32_t steps,
                  uint32_t dim)
{
    unsigned char *out;
    uint32_t magic = MCPK, version = 5u, bytes, secs = 1u, flags = 0u, crc;
    uint32_t id = 1u, total = 32u + 8u + n;
    FILE *f;

    out = (unsigned char *)calloc(1, total);
    if (!out) { fprintf(stderr, "内存不够\n"); return 1; }
    memcpy(out + 32, &id, 4);
    memcpy(out + 36, &n, 4);
    memcpy(out + 40, pay, n);
    bytes = total - 32u;
    crc = crc32(out + 32, bytes);
    memcpy(out, &magic, 4);
    memcpy(out + 4, &version, 4);
    memcpy(out + 8, &bytes, 4);
    memcpy(out + 12, &dim, 4);
    memcpy(out + 16, &steps, 4);
    memcpy(out + 20, &crc, 4);
    memcpy(out + 24, &secs, 4);
    memcpy(out + 28, &flags, 4);
    f = fopen(outp, "wb");
    if (!f) { fprintf(stderr, "写不开 %s\n", outp); return 1; }
    if (fwrite(out, 1, total, f) != total) { fclose(f); fprintf(stderr, "写入不完整\n"); return 1; }
    fclose(f);
    printf("state bytes  = %u\n", total);
    printf("payload      = %u  sections = %u\n", bytes, secs);
    printf("  seg id=1 bytes=%u (weights)\n", n);
    printf("dim          = %u\n", dim);
    printf("crc          = %08x\n", crc);
    return 0;
}

/*
 * -learn <src.state> <out.state> <lr> <horizon>
 *
 * 只改段 5 里的语言学习率与退火除数，其余段原样搬。段 5 必须已经在源件
 * 里——先让 driver 按默认写出一份，再来调它。不在这里凭空补一段，否则
 * 就又成了"另一处自己拼文件"。
 */
static int learn_patch(const unsigned char *src, uint32_t sn, const char *outp,
                       uint32_t lr, uint32_t hor)
{
    struct {
        uint32_t magic;
        uint32_t bytes;
        unsigned char v[sizeof(struct mem_learn)];
    } seg;
    const unsigned char *sl = 0;
    uint32_t sl_len = 0;
    uint32_t magic, bytes, dim, steps, secs, flags, crc, i, off = 32u, ooff, total;
    unsigned char *out;
    FILE *f;
    uint32_t tmp;

    if (sn < 32u) { fprintf(stderr, "源件太短\n"); return 1; }
    memcpy(&magic, src, 4);
    memcpy(&bytes, src + 8, 4);
    memcpy(&dim, src + 12, 4);
    memcpy(&steps, src + 16, 4);
    memcpy(&secs, src + 24, 4);
    memcpy(&flags, src + 28, 4);
    if (magic != MCPK) { fprintf(stderr, "源件不是 MCPK\n"); return 1; }

    total = 32u;
    for (i = 0; i < secs && off + 8u <= 32u + bytes; i++) {
        uint32_t id, len;

        memcpy(&id, src + off, 4);
        memcpy(&len, src + off + 4, 4);
        if (id == 5u) {
            sl = src + off + 8u;
            sl_len = len;
        } else {
            total += 8u + len;
        }
        off += 8u + len;
    }
    if (!sl || sl_len < 8u + (uint32_t)sizeof(struct mem_learn)) {
        fprintf(stderr, "源件没有段 5：先用 driver 写一份，再来调\n");
        return 1;
    }

    seg.magic = 0x4D52504Cu;                 /* LPRM */
    seg.bytes = (uint32_t)sizeof(seg);
    memcpy(seg.v, sl + 8, sizeof(struct mem_learn));
    tmp = lr;
    memcpy(seg.v + offsetof(struct mem_learn, lang_lr), &tmp, 4);
    tmp = hor;
    memcpy(seg.v + offsetof(struct mem_learn, lang_lr_horizon), &tmp, 4);

    total += 8u + (uint32_t)sizeof(seg);
    out = (unsigned char *)calloc(1, total);
    if (!out) { fprintf(stderr, "内存不够\n"); return 1; }

    ooff = 32u;
    off = 32u;
    for (i = 0; i < secs && off + 8u <= 32u + bytes; i++) {
        uint32_t id, len;

        memcpy(&id, src + off, 4);
        memcpy(&len, src + off + 4, 4);
        if (id != 5u) {
            memcpy(out + ooff, src + off, 8u + len);
            ooff += 8u + len;
        }
        off += 8u + len;
    }
    {
        uint32_t sid = 5u, slen = (uint32_t)sizeof(seg);

        memcpy(out + ooff, &sid, 4);
        memcpy(out + ooff + 4, &slen, 4);
        ooff += 8u;
    }
    memcpy(out + ooff, &seg, sizeof(seg));
    ooff += (uint32_t)sizeof(seg);

    magic = MCPK;
    bytes = ooff - 32u;
    crc = crc32(out + 32, bytes);
    {
        uint32_t version = 5u;
        uint32_t nsec_out = secs;   /* 段 5 换了内容，段数不变 */

        memcpy(out, &magic, 4);
        memcpy(out + 4, &version, 4);
        memcpy(out + 8, &bytes, 4);
        memcpy(out + 12, &dim, 4);
        memcpy(out + 16, &steps, 4);
        memcpy(out + 20, &crc, 4);
        memcpy(out + 24, &nsec_out, 4);
        memcpy(out + 28, &flags, 4);
    }

    f = fopen(outp, "wb");
    if (!f) { fprintf(stderr, "写不开 %s\n", outp); return 1; }
    if (fwrite(out, 1, ooff, f) != ooff) { fclose(f); fprintf(stderr, "写入不完整\n"); return 1; }
    fclose(f);

    printf("state bytes  = %u\n", ooff);
    printf("payload      = %u  sections = %u\n", bytes, secs);
    printf("  learn lang_lr=%u horizon=%u\n", lr, hor);
    printf("crc          = %08x\n", crc);
    return 0;
}

int main(int argc, char **argv)
{
    unsigned char *src, *lang, *out;
    long sn = 0, ln = 0;
    uint32_t magic, version, bytes, dim, steps, secs, flags, crc;
    uint32_t i, off = 32, ooff;
    uint32_t id[8], len[8];
    const unsigned char *pay[8];
    uint32_t nsec = 0;
    FILE *f;

    if (argc >= 6 && strcmp(argv[1], "-learn") == 0) {
        src = slurp(argv[2], &sn);
        if (!src) { fprintf(stderr, "读不到输入\n"); return 1; }
        return learn_patch(src, (uint32_t)sn, argv[3],
                           (uint32_t)strtoul(argv[4], NULL, 10),
                           (uint32_t)strtoul(argv[5], NULL, 10));
    }

    if (argc >= 5 && strcmp(argv[1], "-lang") == 0) {
        lang = slurp(argv[2], &ln);
        if (!lang) { fprintf(stderr, "读不到输入\n"); return 1; }
        /* 语言头的维度是 128，不是行为核的 16。段 id 仍是 1，和另一份主件同一条规则。 */
        return mk_one(lang, (uint32_t)ln, argv[3], (uint32_t)atoll(argv[4]), 128u);
    }

    if (argc < 5) {
        fprintf(stderr, "用法: m12mk <forest.state> <lang.act> <out.state> <steps>\n");
        return 1;
    }

    src = slurp(argv[1], &sn);
    lang = slurp(argv[2], &ln);
    if (!src || !lang) { fprintf(stderr, "读不到输入\n"); return 1; }

    /*
     * 语言件两种写法都收：裸权重（.act 那种直接一段 payload），
     * 或者 initbig 造的"单段 .state"（32 字节头 + 8 字节段头 + payload）。
     * 后者必须剥掉 40 字节，否则段 4 会比 bp_size() 大 40，核那边按
     * "不是同一套形状"拒装——这一条曾经把训练成果整轮白扔。
     */
    if (ln >= 40 && le32(lang) == MCPK) {
        uint32_t sbytes = le32(lang + 8), sid = le32(lang + 32),
                 slen = le32(lang + 36);

        if (slen <= (uint32_t)(ln - 40) && sid == 1u) {
            printf("语言件是单段 .state，剥头 %u B → %u B\n", 40u, slen);
            lang += 40;
            ln = (long)slen;
        } else {
            fprintf(stderr, "语言件是 MCPK 但段表读不对（bytes=%u id=%u len=%u）\n",
                    sbytes, sid, slen);
            return 1;
        }
    }

    memcpy(&magic, src, 4);
    memcpy(&version, src + 4, 4);
    memcpy(&bytes, src + 8, 4);
    memcpy(&dim, src + 12, 4);
    memcpy(&steps, src + 16, 4);
    memcpy(&secs, src + 24, 4);
    memcpy(&flags, src + 28, 4);
    if (magic != MCPK) { fprintf(stderr, "forest.state 不是 MCPK\n"); return 1; }

    /*
     * 源件里如果已经有段 4（旧形状的语言头），这里跳过它、用新的一份替上。
     * 原来的写法是"原样搬所有段，再追加段 4"，在源头还没装语言头的那一代
     * 是对的；如今主件都自带段 4，照搬会得到两个段 4，读侧只认先遇到的那个，
     * 新训的权重等于白装。
     */
    for (i = 0; i < secs && nsec < 8u; i++) {
        uint32_t sid, slen;

        memcpy(&sid, src + off, 4);
        memcpy(&slen, src + off + 4, 4);
        off += 8;
        if (sid == 4u) {
            printf("  seg id=4 bytes=%u 旧语言头，换成新的一份\n", slen);
            off += slen;
            continue;
        }
        id[nsec] = sid;
        len[nsec] = slen;
        pay[nsec] = src + off;
        off += slen;
        nsec++;
    }

    /* 新文件 = 头 + 其余各段 + 语言头一段 */
    {
        uint32_t total = 32u;
        for (i = 0; i < nsec; i++) total += 8u + len[i];
        total += 8u + (uint32_t)ln;

        out = (unsigned char *)calloc(1, total);
        if (!out) { fprintf(stderr, "内存不够\n"); return 1; }

        ooff = 32u;
        for (i = 0; i < nsec; i++) {
            memcpy(out + ooff, &id[i], 4);
            memcpy(out + ooff + 4, &len[i], 4);
            ooff += 8u;
            memcpy(out + ooff, pay[i], len[i]);
            ooff += len[i];
        }
        {
            uint32_t lid = 4u, llen = (uint32_t)ln;
            memcpy(out + ooff, &lid, 4);
            memcpy(out + ooff + 4, &llen, 4);
            ooff += 8u;
            memcpy(out + ooff, lang, (size_t)ln);
            ooff += (uint32_t)ln;
        }

        magic = MCPK;
        version = 5u;
        bytes = ooff - 32u;
        /* dim 从源件继承，不写死：合并件的维度就是行为核的维度。 */
        steps = (uint32_t)atoll(argv[4]);
        secs = nsec + 1u;
        flags = 0u;
        crc = crc32(out + 32, bytes);

        memcpy(out, &magic, 4);
        memcpy(out + 4, &version, 4);
        memcpy(out + 8, &bytes, 4);
        memcpy(out + 12, &dim, 4);
        memcpy(out + 16, &steps, 4);
        memcpy(out + 20, &crc, 4);
        memcpy(out + 24, &secs, 4);
        memcpy(out + 28, &flags, 4);

        f = fopen(argv[3], "wb");
        if (!f) { fprintf(stderr, "写不开 %s\n", argv[3]); return 1; }
        if (fwrite(out, 1, ooff, f) != ooff) { fclose(f); fprintf(stderr, "写入不完整\n"); return 1; }
        fclose(f);

        printf("state bytes  = %u\n", ooff);
        printf("payload      = %u  sections = %u\n", bytes, secs);
        for (i = 0; i < nsec; i++)
            printf("  seg id=%u bytes=%u\n", id[i], len[i]);
        printf("  seg id=4 bytes=%ld (language)\n", ln);
        printf("crc          = %08x\n", crc);
        printf("steps        = %u\n", steps);
    }
    return 0;
}
