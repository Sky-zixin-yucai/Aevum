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
    unsigned n, w, off;
    unsigned char *a, *b, *t;

    bp_init();
    bp_set_std(1);

    n = bp_size();
    if (n <= CHEAD + 4u) { printf("bp_size 太短：%u\n", n); return 2; }
    w = n - CHEAD - 4u;          /* 权重段的字节数 = 总长 - 头 - crc */

    a = (unsigned char *)calloc(1, n);
    b = (unsigned char *)calloc(1, n);
    t = (unsigned char *)calloc(1, n);
    if (!a || !b || !t) { printf("oom\n"); return 2; }

    off = bp_get(a, n);
    ok("写出来就是 bp_size() 那么长", off == n, "got %u, want %u", off, n);
    ok("头 magic 是 BPRT", get32(a) == MAGIC7, "%08x", get32(a));
    ok("头 bytes 与总长一致", get32(a + 2 * 4) == n, "%u", get32(a + 2 * 4));
    ok("头 wbytes 与权重段一致", get32(a + 15 * 4) == w, "%u vs %u", get32(a + 15 * 4), w);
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
    put32(t, 0x11111111u);
    ok("魔数不认识 → 拒", bp_set(t, n) == 0, "");

    memcpy(t, a, n);
    put32(t + 4, 99u);                     /* 版本 1 → 99 */
    ok("版本不认识 → 拒", bp_set(t, n) == 0, "");

    ok("把内胆单独当老档读，仍认", bp_set(a + CHEAD, w) == 1, "%u B", w);
    ok("老档长度差一字节 → 拒", bp_set(a + CHEAD, w - 1) == 0, "");

    printf("\n%s（%d 项不过）\n", fails ? "FAIL" : "PASS", fails);
    free(a); free(b); free(t);
    return fails ? 1 : 0;
}
