/* 落盘容器的自检：写读往返、篡改必拒、老档（裸段）仍认。
 *
 * 用法：state_selftest
 * 只在小配置下编（VOCAB=16 DIM=8 LAYER=2 CTX=4），
 * 全尺寸一次前向几百毫秒，这类检查跑不动。
 *
 * 为什么值得有这一条：容器最重要的性质不是"能存"，是"存错了会被拦住"。
 * 一个只会 PASS 的检查没有意义，所以下面每条都要求"拒"。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "lang.h"

#define MAGIC7 0x42505254u   /* 容器 */
#define MAGIC6 0x42505253u   /* 权重段自己的头（老档） */
#define CHEAD  96u

static int fails;

static void ok(const char *what, int cond, const char *fmt, ...)
{
    char d[192];

    d[0] = 0;
    if (fmt) {
        va_list ap;

        va_start(ap, fmt);
        vsnprintf(d, sizeof d, fmt, ap);
        va_end(ap);
    }
    if (!cond)
        fails++;
    printf("%-38s %s%s%s\n", what, cond ? "PASS" : "FAIL",
           d[0] ? "   " : "", d);
}

static void put32(unsigned char *p, unsigned v) { memcpy(p, &v, 4); }
static unsigned get32(const unsigned char *p) { unsigned v; memcpy(&v, p, 4); return v; }

int main(void)
{
    unsigned n, w, mb, off;
    unsigned char *a, *b, *t;

    bp_init();
    bp_set_std(1);

    n = bp_size();
    if (n <= CHEAD + 4u) { printf("bp_size 太短：%u\n", n); return 2; }

    a = (unsigned char *)calloc(1, n);
    b = (unsigned char *)calloc(1, n);
    t = (unsigned char *)calloc(1, n);
    if (!a || !b || !t) { printf("oom\n"); return 2; }

    off = bp_get(a, n);
    ok("写出来就是 bp_size() 那么长", off == n, "got %u, want %u", off, n);
    ok("头 magic 是 BPRT", get32(a) == MAGIC7, "%08x", get32(a));
    ok("头 bytes 与总长一致", get32(a + 2 * 4) == n, "%u", get32(a + 2 * 4));
    /* 两段各自报长度：权重段 + 成熟度段 + 头 + crc 才等于总长。 */
    w = get32(a + 15 * 4);                 /* wbytes：权重段 */
    mb = get32(a + 18 * 4);                /* matbytes：成熟度段 */
    ok("头 wbytes + matbytes + 头 + crc == 总长",
       w + mb + CHEAD + 4u == n, "%u+%u+%u+4 = %u，总长 %u",
       w, mb, (unsigned)CHEAD, w + mb + CHEAD + 4u, n);
    ok("flags 置了成熟度位", mb > 0u && (get32(a + 5 * 4) & 1u) == 1u,
       "flags %08x，matbytes %u", get32(a + 5 * 4), mb);
    ok("头自述的形状与本版一致",
       get32(a + 6 * 4) == (unsigned)BP_VOCAB && get32(a + 7 * 4) == (unsigned)BP_EMB &&
       get32(a + 8 * 4) == (unsigned)BP_HID && get32(a + 9 * 4) == (unsigned)BP_LAYER &&
       get32(a + 10 * 4) == (unsigned)BP_HEAD && get32(a + 11 * 4) == (unsigned)BP_CTX &&
       get32(a + 12 * 4) == (unsigned)BP_FF,
       "词表 %u 嵌入 %u 隐藏 %u 层 %u 头 %u 窗口 %u 前馈 %u",
       get32(a + 6 * 4), get32(a + 7 * 4), get32(a + 8 * 4), get32(a + 9 * 4),
       get32(a + 10 * 4), get32(a + 11 * 4), get32(a + 12 * 4));
    ok("权重段自己还带着老档魔数", get32(a + CHEAD) == MAGIC6, "%08x", get32(a + CHEAD));

    ok("自己写出来的自己认得", bp_set(a, n) == 1, "");
    ok("读完再写，权重段逐字节相同",
       bp_get(b, n) == n && memcmp(a + CHEAD, b + CHEAD, w) == 0, "");
    ok("读完再写，成熟度段逐字节相同",
       bp_get(b, n) == n && memcmp(a + CHEAD + w, b + CHEAD + w, mb) == 0, "");

    memcpy(t, a, n);
    put32(t + 7 * 4, 4u);                  /* 嵌入宽 8 → 4 */
    ok("形状不符 → 拒", bp_set(t, n) == 0, "");

    memcpy(t, a, n);
    put32(t + 2 * 4, n - 1);               /* 头说少一字节 */
    ok("bytes 对不上 → 拒", bp_set(t, n) == 0, "");

    memcpy(t, a, n);
    t[CHEAD + 5] ^= 0xFF;                  /* 权重段被动过一个字节 */
    ok("权重段被动过 → crc 拒", bp_set(t, n) == 0, "");

    memcpy(t, a, n);
    t[CHEAD + w] ^= 0xFF;                  /* 成熟度段被动过一个字节 */
    ok("成熟度段被动过 → crc 拒", bp_set(t, n) == 0, "");

    memcpy(t, a, n);
    put32(t + 18 * 4, 7u);                 /* matbytes 报个花的 */
    ok("成熟度段长度对不上 → 拒", bp_set(t, n) == 0, "");

    memcpy(t, a, n);
    put32(t, 0x11111111u);
    ok("魔数不认识 → 拒", bp_set(t, n) == 0, "");

    memcpy(t, a, n);
    put32(t + 4, 99u);                     /* 版本 1 → 99 */
    ok("版本不认识 → 拒", bp_set(t, n) == 0, "");

    ok("把内胆单独当老档读，仍认", bp_set(a + CHEAD, w) == 1, "%u B", w);
    ok("老档长度差一字节 → 拒", bp_set(a + CHEAD, w - 1) == 0, "");

    /* ---- 成熟度：定型的那一步真的不动 ---- */
    {
        unsigned short ctx[4] = {0, 1, 2, 3};

        /*
         * 比的是权重段第 8 字节往后：前 8 字节是"魔数 + 步数"，
         * bps_apply 每调一次 bpstep++，那 4 个字节必然变，别把它算成"权重动了"。
         */
        bp_get(a, n);
        bps_grad_zero();
        (void)bps_back_step(ctx, 3, 0, 1);      /* 造一份真梯度 */
        bps_mat_fill(255);                      /* 全部定型 */
        (void)bps_apply(0.05, 0.0, 0);
        bp_get(b, n);
        ok("m=255 全部定型 → 权重一步不动",
           memcmp(a + CHEAD + 8, b + CHEAD + 8, w - 8) == 0, "");

        bp_get(a, n);
        bps_grad_zero();
        (void)bps_back_step(ctx, 3, 0, 1);
        bps_mat_fill(0);                        /* 全部最软 */
        (void)bps_apply(0.05, 0.0, 0);
        bp_get(b, n);
        ok("m=0 全部最软 → 权重确实变了",
           memcmp(a + CHEAD + 8, b + CHEAD + 8, w - 8) != 0, "");

        /* adv 记账：好一批就涨一分，差一批就退一半。 */
        {
            unsigned k2, nz = 0, first = 0;

            bp_get(a, n);
            bps_grad_zero();
            (void)bps_back_step(ctx, 3, 0, 1);
            bps_mat_fill(0);
            (void)bps_apply(0.05, 0.0, 1);      /* adv>0：这一批有改进 */
            bp_get(b, n);
            for (k2 = 0; k2 < mb; k2++)
                if (b[CHEAD + w + k2]) { nz++; if (!first) first = b[CHEAD + w + k2]; }
            ok("adv>0 → 被推过的格成熟度涨一分",
               nz > 0u && first == 1u, "非零格 %u，首格 m=%u", nz, first);

            bp_get(a, n);
            bps_grad_zero();
            (void)bps_back_step(ctx, 3, 0, 1);
            bps_mat_fill(200);
            (void)bps_apply(0.05, 0.0, -1);     /* adv<0：这一批退步 */
            bp_get(b, n);
            nz = 0; first = 0;
            for (k2 = 0; k2 < mb; k2++)
                if (b[CHEAD + w + k2]) { nz++; if (!first) first = b[CHEAD + w + k2]; }
            ok("adv<0 → 成熟的格退一半（200 → 100）",
               nz > 0u && first == 100u, "非零格 %u，首格 m=%u", nz, first);
        }
    }

    /* ---- 谱系：这份权重基于谁，读完再写不能丢 ---- */
    {
        bp_fam_set("gpt2-768x12");
        ok("谱系名写进头 80 字节",
           bp_get(a, n) == n && strncmp((char *)a + 80, "gpt2-768x12", 11) == 0 &&
           a[80 + 11] == 0, "%s", (char *)a + 80);

        ok("带谱系的自己认得", bp_set(a, n) == 1, "");
        ok("读进再写，谱系名不丢",
           bp_get(b, n) == n && strncmp((char *)b + 80, "gpt2-768x12", 11) == 0,
           "%s", (char *)b + 80);

        memcpy(t, a, n);
        memcpy(t + 80, "other-arch", 10);
        ok("谱系不同不拒（它只记来源，不判能不能加载）", bp_set(t, n) == 1, "");

        bp_fam_set(NULL);
        ok("没指定谱系 → 记 aevum-std",
           bp_get(a, n) == n && strcmp((char *)a + 80, "aevum-std") == 0,
           "%s", (char *)a + 80);
    }

    printf("\n%s（%d 项不过）\n", fails ? "FAIL" : "PASS", fails);
    free(a); free(b); free(t);
    return fails ? 1 : 0;
}
