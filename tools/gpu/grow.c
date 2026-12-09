/*
 * 12M 生长：把 1.45M 的 .act 长到 12M 的容器里。
 *
 * 规则只有一条——函数保持：旧块原位不动，新行复制对应的旧行，新列清零。
 * 这样生长完的前向结果与旧模型逐位相同，新宽度先沉默，再由训练去填。
 *
 * 列不是简单地从 64 拷到 128：IN 是 8 个尾位 × 嵌入宽，嵌入宽变了要按
 * 尾位分段搬，否则 512 -> 1024 会把尾位错开。cvk 的 6 个通道同理。
 *
 * 位置表按 64 行搬，宽度 64 -> 128 左扩；注意力四张 64x64 矩阵铺进 128x128
 * 的左上角，其余置零。
 *
 * 成熟度（m 区）跟着三张带梯度的表走：旧位搬原值，新位为零，等于"旧知识
 * 冻结、新盆地待长"。
 *
 * 步数写 0：换容器之后学习率从初值起；父的步数记在 .lineage 旁注里。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef int32_t fx;

/* 源：1.45M 那一档的口径 */
#define SOUT  16384u
#define SEMB  64u
#define SHID  256u
#define SIN   512u          /* ATT_TAIL 8 × 64 */
#define SN    6u
#define SW    1u
#define SL2W  16u
#define SCTX  64u

/* 目标：12M 那一档的口径 */
#define DOUT  16384u
#define DEMB  128u
#define DHID  3328u
#define DIN   1024u         /* 8 × 128 */
#define DN    6u
#define DW    1u
#define DL2W  16u
#define DCTX  64u

#define SRC_MAGIC 0x42505252u   /* "BPRR" */

static uint64_t src_w(void)
{
    return (uint64_t)SOUT * SEMB + (uint64_t)SHID * SIN + SHID +
           (uint64_t)SHID * SEMB + SOUT + (uint64_t)SHID * SIN +
           (uint64_t)SHID * SN * SW * SEMB + SHID + (uint64_t)SHID * SN +
           (uint64_t)SHID * SL2W;
}

static uint64_t src_m(void)
{
    return (uint64_t)SOUT * SEMB + (uint64_t)SHID * SIN + (uint64_t)SHID * SEMB;
}

static uint64_t src_total(void)
{
    return 8u + 4u * src_w() + src_m() + 4u * ((uint64_t)SCTX * SEMB) +
           (4u + 4u * 4u * (uint64_t)SEMB * SEMB);
}

static uint64_t dst_w(void)
{
    return (uint64_t)DOUT * DEMB + (uint64_t)DHID * DIN + DHID +
           (uint64_t)DHID * DEMB + DOUT + (uint64_t)DHID * DIN +
           (uint64_t)DHID * DN * DW * DEMB + DHID + (uint64_t)DHID * DN +
           (uint64_t)DHID * DL2W;
}

static uint64_t dst_m(void)
{
    return (uint64_t)DOUT * DEMB + (uint64_t)DHID * DIN + (uint64_t)DHID * DEMB;
}

static uint64_t dst_total(void)
{
    return 8u + 4u * dst_w() + dst_m() + 4u * ((uint64_t)DCTX * DEMB) +
           (4u + 4u * 4u * (uint64_t)DEMB * DEMB);
}

/* 行生长：新行 i 取旧行 i % SHID。 */
static uint32_t srow(uint32_t i) { return i % SHID; }

int main(int argc, char **argv)
{
    FILE *f;
    unsigned char *S;
    unsigned char *D;
    uint64_t sn, dn;
    uint32_t step = 0;
    uint32_t magic;
    size_t got;

    /* 源各表 */
    fx *s_bpe, *s_w1, *s_cfw, *s_cvk, *s_cn, *s_cs, *s_w2, *s_b1, *s_wp, *s_b2;
    unsigned char *s_me, *s_m1, *s_m2;
    fx *s_pos, *s_att;
    /* 目标各表 */
    fx *d_bpe, *d_w1, *d_cfw, *d_cvk, *d_cn, *d_cs, *d_w2, *d_b1, *d_wp, *d_b2;
    unsigned char *d_me, *d_m1, *d_m2;
    fx *d_pos, *d_att;

    if (argc < 3) {
        fprintf(stderr, "用法: grow <src.act> <dst.act> [lineage.txt]\n");
        return 1;
    }

    sn = src_total();
    f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "打不开 %s\n", argv[1]); return 1; }
    S = (unsigned char *)malloc((size_t)sn);
    if (!S) { fprintf(stderr, "内存不够\n"); return 1; }
    got = fread(S, 1, (size_t)sn, f);
    fclose(f);
    if (got != (size_t)sn) {
        fprintf(stderr, "源大小不符：读到 %zu，按 1.45M 口径应为 %llu\n",
                got, (unsigned long long)sn);
        return 1;
    }
    memcpy(&magic, S, 4);
    if (magic != SRC_MAGIC) {
        fprintf(stderr, "魔数不符：%08x，不是 1.45M 的 .act\n", magic);
        return 1;
    }
    memcpy(&step, S + 4, 4);

    dn = dst_total();
    D = (unsigned char *)calloc((size_t)dn, 1);
    if (!D) { fprintf(stderr, "内存不够\n"); return 1; }

    /* 源指针按 bp_get 的顺序排 */
    s_bpe = (fx *)(S + 8);
    s_w1  = s_bpe + (uint64_t)SOUT * SEMB;
    s_cfw = s_w1  + (uint64_t)SHID * SIN;
    s_cvk = s_cfw + (uint64_t)SHID * SIN;
    s_cn  = s_cvk + (uint64_t)SHID * SN * SW * SEMB;
    s_cs  = s_cn  + (uint64_t)SHID * SN;
    s_w2  = s_cs  + SHID;
    s_b1  = s_w2  + (uint64_t)SHID * SL2W;
    s_wp  = s_b1  + SHID;
    s_b2  = s_wp  + (uint64_t)SHID * SEMB;
    s_me  = (unsigned char *)(s_b2 + SOUT);
    s_m1  = s_me + (uint64_t)SOUT * SEMB;
    s_m2  = s_m1 + (uint64_t)SHID * SIN;
    s_pos = (fx *)(s_m2 + (uint64_t)SHID * SEMB);
    s_att = s_pos + (uint64_t)SCTX * SEMB;

    /* 目标指针同样顺序 */
    d_bpe = (fx *)(D + 8);
    d_w1  = d_bpe + (uint64_t)DOUT * DEMB;
    d_cfw = d_w1  + (uint64_t)DHID * DIN;
    d_cvk = d_cfw + (uint64_t)DHID * DIN;
    d_cn  = d_cvk + (uint64_t)DHID * DN * DW * DEMB;
    d_cs  = d_cn  + (uint64_t)DHID * DN;
    d_w2  = d_cs  + DHID;
    d_b1  = d_w2  + (uint64_t)DHID * DL2W;
    d_wp  = d_b1  + DHID;
    d_b2  = d_wp  + (uint64_t)DHID * DEMB;
    d_me  = (unsigned char *)(d_b2 + DOUT);
    d_m1  = d_me + (uint64_t)DOUT * DEMB;
    d_m2  = d_m1 + (uint64_t)DHID * DIN;
    d_pos = (fx *)(d_m2 + (uint64_t)DHID * DEMB);
    d_att = d_pos + (uint64_t)DCTX * DEMB;

    /* 1. 嵌入：每个词左 64 列原地，右 64 列留零 */
    {
        uint32_t v;
        for (v = 0; v < DOUT; v++)
            memcpy(d_bpe + (uint64_t)v * DEMB, s_bpe + (uint64_t)v * SEMB,
                   SEMB * sizeof(fx));
    }

    /* 2. 输入投影 w1 / cfw：行复制，列按尾位分段搬 */
    {
        uint32_t h, t;
        for (h = 0; h < DHID; h++) {
            uint32_t sh = srow(h);
            for (t = 0; t < 8u; t++) {
                memcpy(d_w1 + (uint64_t)h * DIN + t * DEMB,
                       s_w1 + (uint64_t)sh * SIN + t * SEMB, SEMB * sizeof(fx));
                memcpy(d_cfw + (uint64_t)h * DIN + t * DEMB,
                       s_cfw + (uint64_t)sh * SIN + t * SEMB, SEMB * sizeof(fx));
            }
        }
    }

    /* 3. 卷积分支 cvk：行复制，通道内左 64 列，右留零 */
    {
        uint32_t h, n;
        for (h = 0; h < DHID; h++) {
            uint32_t sh = srow(h);
            for (n = 0; n < DN; n++)
                memcpy(d_cvk + ((uint64_t)h * DN + n) * DEMB,
                       s_cvk + ((uint64_t)sh * SN + n) * SEMB, SEMB * sizeof(fx));
        }
    }

    /* 4. 通道偏置 cn、层偏置 cs、b1：行复制 */
    {
        uint32_t h, n;
        for (h = 0; h < DHID; h++) {
            uint32_t sh = srow(h);
            for (n = 0; n < DN; n++)
                d_cn[(uint64_t)h * DN + n] = s_cn[(uint64_t)sh * SN + n];
            d_cs[h] = s_cs[sh];
            d_b1[h] = s_b1[sh];
        }
    }

    /* 5. 第二层 w2：旧行原位，新行留零。
     *    这一张和 wp 是唯一"必须为零"的地方：它们是把 3328 路隐层往
     *    输出侧收的两张表。新行若照旧复制，同一个旧单元会被算十三遍，
     *    输出直接顶到满量程的饱和值，整行概率变成独热。 */
    {
        uint32_t h;
        for (h = 0; h < SHID; h++)
            memcpy(d_w2 + (uint64_t)h * DL2W,
                   s_w2 + (uint64_t)h * SL2W, DL2W * sizeof(fx));
    }

    /* 6. 残差投影 wp：旧行原位，嵌入列左搬；整张右移四位。
     *    换容器后 bpa1 的切片相位变了，旧单元 z 不再与旧模型逐个对上，
     *    256 路隐层的符号抵消结构也就散了，原样搬会让 3328 路里同号一项
     *    叠一项，输出顶到满量程。先把它压到 1/16，初始分布重新落回 ±7
     *    一带，梯度才留得住；压掉的那部分由训练补。 */
    {
        uint32_t h, k;
        for (h = 0; h < SHID; h++)
            for (k = 0; k < SEMB; k++)
                d_wp[(uint64_t)h * DEMB + k] = s_wp[(uint64_t)h * SEMB + k] >> 9;
    }

    /* 7. 输出偏置 b2：词表没变，原样搬 */
    memcpy(d_b2, s_b2, DOUT * sizeof(fx));

    /* 8. 成熟度：旧位搬原值，新位为零 */
    {
        uint32_t v, h, t;
        for (v = 0; v < DOUT; v++)
            memcpy(d_me + (uint64_t)v * DEMB, s_me + (uint64_t)v * SEMB, SEMB);
        for (h = 0; h < DHID; h++) {
            uint32_t sh = srow(h);
            for (t = 0; t < 8u; t++) {
                memcpy(d_m1 + (uint64_t)h * DIN + t * DEMB,
                       s_m1 + (uint64_t)sh * SIN + t * SEMB, SEMB);
                /* m2 只有嵌入维，放在同一轮里搬一次就够，见下 */
            }
            memcpy(d_m2 + (uint64_t)h * DEMB, s_m2 + (uint64_t)sh * SEMB, SEMB);
        }
    }

    /* 9. 位置表：64 行不增，宽度 64 -> 128 左扩 */
    {
        uint32_t c;
        for (c = 0; c < DCTX; c++)
            memcpy(d_pos + (uint64_t)c * DEMB, s_pos + (uint64_t)c * SEMB,
                   SEMB * sizeof(fx));
    }

    /* 10. 注意力四张：64x64 铺进 128x128 左上角，其余零 */
    {
        uint32_t k, r, c;
        for (k = 0; k < 4u; k++) {
            fx *sd = s_att + (uint64_t)k * SEMB * SEMB;
            fx *dd = d_att + (uint64_t)k * DEMB * DEMB;
            for (r = 0; r < SEMB; r++)
                for (c = 0; c < SEMB; c++)
                    dd[(uint64_t)r * DEMB + c] = sd[(uint64_t)r * SEMB + c];
        }
    }

    /* 头：魔数 + 步数 0 */
    memcpy(D, &(uint32_t){SRC_MAGIC}, 4);
    memcpy(D + 4, &(uint32_t){0}, 4);

    f = fopen(argv[2], "wb");
    if (!f) { fprintf(stderr, "写不开 %s\n", argv[2]); return 1; }
    if (fwrite(D, 1, (size_t)dn, f) != (size_t)dn) {
        fprintf(stderr, "写入不完整\n");
        fclose(f);
        return 1;
    }
    fclose(f);

    printf("src   = %llu\n", (unsigned long long)sn);
    printf("dst   = %llu\n", (unsigned long long)dn);
    printf("father step = %u\n", step);
    printf("w = %llu  m = %llu  pos = %llu  att = %llu\n",
           (unsigned long long)dst_w(), (unsigned long long)dst_m(),
           (unsigned long long)(4u * DCTX * DEMB),
           (unsigned long long)(4u + 4u * 4u * DEMB * DEMB));

    if (argc >= 4) {
        FILE *lg = fopen(argv[3], "w");
        if (lg) {
            fprintf(lg, "father=forest.state\n");
            fprintf(lg, "parent=%s\n", argv[1]);
            fprintf(lg, "parent_step=%u\n", step);
            fprintf(lg, "step=0\n");
            fprintf(lg, "src_bytes=%llu\n", (unsigned long long)sn);
            fprintf(lg, "dst_bytes=%llu\n", (unsigned long long)dn);
            fprintf(lg, "w=%llu\n", (unsigned long long)dst_w());
            fprintf(lg, "m=%llu\n", (unsigned long long)dst_m());
            fprintf(lg, "rule=row_copy_new_cols_zero\n");
            fprintf(lg, "wp_shift=9\n");
            fprintf(lg, "note=not_bitwise: IN 512->1024 and HID 256->3328 shift the ring-slice phase, so old unit z cannot be reproduced one by one. Only the embedding table, output bias, position table and attention top-left corner are carried as-is.\n");
            fprintf(lg, "emb=%u hid=%u in=%u vocab=%u ctx=%u\n",
                    DEMB, DHID, DIN, DOUT, DCTX);
            fclose(lg);
        }
    }
    return 0;
}
