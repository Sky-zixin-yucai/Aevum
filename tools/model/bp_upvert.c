/*  bp_upvert —— 把 2048 词表的 .act 迁到 16384 词表，按字符对齐，权重不重训。
 *
 *  bp_upvert <old.act> <old_vocab.txt> <new_vocab.txt> <new.act>
 *
 *  旧词表 vocab2k.txt 是单行连排的 2047 个字符（id 0..2046，unk 2047）。
 *  新词表 vocab_full.txt 是一行一个字（第 k 行 = id k，id 0 为 unk 槽）。
 *
 *  规则:
 *    新字在旧表里 -> 嵌入行、输出偏置、成熟度原样搬过去；
 *    新字不在旧表 -> 嵌入行搬旧 unk 那行（"生僻字平均"先验），
 *                    输出偏置 = 旧 unk 偏置 - ln(新字数)，让它们的总概率
 *                    质量仍等于旧模型里那一个 unk，softmax 分母不被摊薄。
 *  除嵌入表(含成熟度)与输出偏置外，其余块逐字节照抄；step 不变。         */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#define V0 2048
#define V1 16384
#define EMB 64
#define HID 256
#define IN 512
#define NV 6
#define L2W 16
#define CTX 64
#define ATT 65540
#define MAGIC5 0x42505252u

#define SZ_E(V)  ((size_t)(V) * EMB)
#define SZ_W1    ((size_t)HID * IN)
#define SZ_CF    ((size_t)HID * IN)
#define SZ_CK    ((size_t)HID * NV * EMB)
#define SZ_CN    ((size_t)HID * NV)
#define SZ_CS    ((size_t)HID)
#define SZ_W2    ((size_t)HID * L2W)
#define SZ_B1    ((size_t)HID)
#define SZ_WP    ((size_t)HID * EMB)
#define SZ_B2(V) ((size_t)(V))
#define W_TOT(V) (SZ_E(V) + SZ_W1 + SZ_CF + SZ_CK + SZ_CN + SZ_CS + SZ_W2 + SZ_B1 + SZ_WP + SZ_B2(V))
#define M_TOT(V) (SZ_E(V) + SZ_W1 + SZ_WP)
#define SZ_POS   ((size_t)CTX * EMB)
#define SIZE(V)  (8 + 4 * W_TOT(V) + M_TOT(V) + 4 * SZ_POS + ATT)

static unsigned char *slurp(const char *path, size_t *psz) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "打不开: %s\n", path); return NULL; }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)sz);
    if (!b) { fclose(f); return NULL; }
    if ((long)fread(b, 1, (size_t)sz, f) != sz) { free(b); fclose(f); return NULL; }
    fclose(f);
    *psz = (size_t)sz;
    return b;
}

/* 从 UTF-8 流里取一个码点，返回消耗字节数 */
static size_t take_cp(const unsigned char *b, size_t n, uint32_t *cp) {
    unsigned char c = b[0];
    if (c < 0x80) { *cp = c; return 1; }
    if ((c & 0xE0) == 0xC0 && n >= 2) { *cp = ((c & 0x1F) << 6) | (b[1] & 0x3F); return 2; }
    if ((c & 0xF0) == 0xE0 && n >= 3) { *cp = ((c & 0x0F) << 12) | ((b[1] & 0x3F) << 6) | (b[2] & 0x3F); return 3; }
    if ((c & 0xF8) == 0xF0 && n >= 4) { *cp = ((c & 0x07) << 18) | ((b[1] & 0x3F) << 12) | ((b[2] & 0x3F) << 6) | (b[3] & 0x3F); return 4; }
    *cp = 0xFFFFFFFFu; return 1;
}

#define OC (1u << 13)
static uint32_t okey[OC];      /* cp */
static int32_t  oval[OC];      /* 旧 id，-1 空 */
static uint32_t ohash(uint32_t x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }

static void oput(uint32_t cp, int32_t id) {
    uint32_t i = ohash(cp) & (OC - 1);
    while (oval[i] >= 0 && okey[i] != cp) i = (i + 1) & (OC - 1);
    okey[i] = cp; oval[i] = id;
}
static int32_t oget(uint32_t cp) {
    uint32_t i = ohash(cp) & (OC - 1);
    while (oval[i] >= 0) { if (okey[i] == cp) return oval[i]; i = (i + 1) & (OC - 1); }
    return -1;
}

int main(int argc, char **argv) {
    if (argc < 5) { fprintf(stderr, "用法: bp_upvert <old.act> <old_vocab.txt> <new_vocab.txt> <new.act>\n"); return 1; }

    size_t n0 = 0; unsigned char *b0 = slurp(argv[1], &n0);
    if (!b0) return 1;
    if (n0 != SIZE(V0)) { fprintf(stderr, "旧档大小 %zu，预期 %zu\n", n0, SIZE(V0)); return 1; }
    uint32_t magic = *(uint32_t *)b0;
    if (magic != MAGIC5) { fprintf(stderr, "魔数不对: %08X\n", magic); return 1; }
    uint32_t step = *(uint32_t *)(b0 + 4);

    /* 旧词表：单行连排 */
    size_t nv0 = 0; unsigned char *v0b = slurp(argv[2], &nv0);
    if (!v0b) return 1;
    for (size_t i = 0; i < OC; i++) oval[i] = -1;
    int nold = 0;
    size_t p = 0;
    while (p < nv0) {
        uint32_t cp; size_t k = take_cp(v0b + p, nv0 - p, &cp);
        if (cp == '\n' || cp == '\r') { p += k; continue; }
        if (cp != 0xFFFFFFFFu) oput(cp, nold);
        nold++; p += k;
    }
    free(v0b);
    if (nold != V0 - 1) { fprintf(stderr, "旧词表字符数 %d，预期 %d\n", nold, V0 - 1); return 1; }

    /* 新词表：一行一个字，含 \\n \\r \\\\ 转义 */
    size_t nv1 = 0; unsigned char *v1b = slurp(argv[3], &nv1);
    if (!v1b) return 1;
    uint32_t *newcp = calloc(V1, sizeof(uint32_t));
    int nnew = 0;
    p = 0;
    while (p < nv1) {
        /* 取一行 */
        size_t e = p;
        while (e < nv1 && v1b[e] != '\n') e++;
        size_t L = e - p;
        while (L && v1b[p + L - 1] == '\r') L--;
        if (L) {
            uint32_t cp;
            if (L == 2 && v1b[p] == '\\') {
                char c2 = (char)v1b[p + 1];
                cp = (c2 == 'n') ? 10 : (c2 == 'r') ? 13 : (uint32_t)(unsigned char)c2;
            } else {
                take_cp(v1b + p, L, &cp);
            }
            newcp[++nnew] = cp;
        }
        p = e + 1;
    }
    free(v1b);
    if (nnew != 14839) {
        fprintf(stderr, "注意：新词表 %d 行（预期 14839）\n", nnew);
    }
    if (nnew >= V1 - 1) { fprintf(stderr, "新词表超出容量\n"); return 1; }

    size_t n1 = SIZE(V1);
    unsigned char *b1 = calloc(1, n1);
    if (!b1) { fprintf(stderr, "内存不够\n"); return 1; }
    *(uint32_t *)b1 = MAGIC5;
    *(uint32_t *)(b1 + 4) = step;

    /* 旧块指针 */
    const unsigned char *oe = b0 + 8;
    size_t off = 8 + 4 * SZ_E(V0);
    const unsigned char *ow1 = b0 + off; off += 4 * SZ_W1;
    const unsigned char *ocf = b0 + off; off += 4 * SZ_CF;
    const unsigned char *ock = b0 + off; off += 4 * SZ_CK;
    const unsigned char *ocn = b0 + off; off += 4 * SZ_CN;
    const unsigned char *ocs = b0 + off; off += 4 * SZ_CS;
    const unsigned char *ow2 = b0 + off; off += 4 * SZ_W2;
    const unsigned char *ob1 = b0 + off; off += 4 * SZ_B1;
    const unsigned char *owp = b0 + off; off += 4 * SZ_WP;
    const unsigned char *ob2 = b0 + off; off += 4 * SZ_B2(V0);
    const unsigned char *ome = b0 + off; off += M_TOT(V0) - SZ_W1 - SZ_WP;
    const unsigned char *om1 = b0 + off; off += SZ_W1;
    const unsigned char *om2 = b0 + off; off += SZ_WP;
    const unsigned char *opos = b0 + off; off += 4 * SZ_POS;
    const unsigned char *oatt = b0 + off;

    const int32_t *oe32 = (const int32_t *)oe;
    const int32_t *ob232 = (const int32_t *)ob2;
    int32_t unk_e[EMB];
    memcpy(unk_e, oe32 + (size_t)(V0 - 1) * EMB, sizeof unk_e);
    int32_t unk_b2 = ob232[V0 - 1];
    const unsigned char *unk_me = ome + (size_t)(V0 - 1) * EMB;

    /* 新块 */
    unsigned char *ne = b1 + 8;
    unsigned char *nw1 = ne + 4 * SZ_E(V1);
    unsigned char *ncf = nw1 + 4 * SZ_W1;
    unsigned char *nck = ncf + 4 * SZ_CF;
    unsigned char *ncn = nck + 4 * SZ_CK;
    unsigned char *ncs = ncn + 4 * SZ_CN;
    unsigned char *nw2 = ncs + 4 * SZ_CS;
    unsigned char *nb1 = nw2 + 4 * SZ_W2;
    unsigned char *nwp = nb1 + 4 * SZ_B1;
    unsigned char *nb2 = nwp + 4 * SZ_WP;
    unsigned char *nme = nb2 + 4 * SZ_B2(V1);
    unsigned char *nm1 = nme + M_TOT(V1) - SZ_W1 - SZ_WP;
    unsigned char *nm2 = nm1 + SZ_W1;
    unsigned char *npos = nm2 + SZ_WP;

    memcpy(nw1, ow1, 4 * SZ_W1);
    memcpy(ncf, ocf, 4 * SZ_CF);
    memcpy(nck, ock, 4 * SZ_CK);
    memcpy(ncn, ocn, 4 * SZ_CN);
    memcpy(ncs, ocs, 4 * SZ_CS);
    memcpy(nw2, ow2, 4 * SZ_W2);
    memcpy(nb1, ob1, 4 * SZ_B1);
    memcpy(nwp, owp, 4 * SZ_WP);
    memcpy(nm1, om1, SZ_W1);
    memcpy(nm2, om2, SZ_WP);
    memcpy(npos, opos, 4 * SZ_POS);
    memcpy(npos + 4 * SZ_POS, oatt, ATT);

    int32_t *ne32 = (int32_t *)ne;
    int32_t *nb232 = (int32_t *)nb2;
    int hit = 0, miss = 0;
    for (int k = 1; k <= nnew; k++) if (oget(newcp[k]) < 0) miss++;
    double ln = (miss > 0) ? log((double)miss) : 0.0;
    int32_t pen = (int32_t)(ln * (double)(1 << 20));

    /* id 0 是 unk 槽，新编码从不产生；给极负偏置，别被采样到 */
    nb232[0] = (int32_t)(-(40 << 20));

    for (int k = 1; k <= nnew; k++) {
        int32_t old = oget(newcp[k]);
        if (old >= 0) {
            memcpy(ne32 + (size_t)k * EMB, oe32 + (size_t)old * EMB, EMB * sizeof(int32_t));
            nb232[k] = ob232[old];
            memcpy(nme + (size_t)k * EMB, ome + (size_t)old * EMB, EMB);
            hit++;
        } else {
            memcpy(ne32 + (size_t)k * EMB, unk_e, EMB * sizeof(int32_t));
            nb232[k] = unk_b2 - pen;
            memcpy(nme + (size_t)k * EMB, unk_me, EMB);
        }
    }

    FILE *f = fopen(argv[4], "wb");
    if (!f) { fprintf(stderr, "写不了: %s\n", argv[4]); return 1; }
    fwrite(b1, 1, n1, f);
    fclose(f);

    printf("step=%u  旧大小=%zu  新大小=%zu\n", step, n0, n1);
    printf("新表行数=%d  有旧对应=%d  新字=%d  惩罚=%d %.4f nats\n", nnew, hit, miss, pen, ln);
    printf("旧 unk 偏置=%d  新字偏置=%d\n", unk_b2, unk_b2 - pen);
    return 0;
}
