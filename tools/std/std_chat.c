/*
 * 常驻的一次前向：给 chat_talk.py 当后端，接我们自己的 .state（BP_MAGIC6）。
 *
 *   std_chat <state> <temp_q> <topk>
 *
 * 协议（每行一次）：
 *   进：n id1 id2 ... idn     —— n 是窗口里有效 token 数，从位置 0 开始贴
 *   出：一个 token id          —— 按 temp/topk 采样或贪心
 *
 * temp_q 是 1/65536 为单位的温度（与 chat_talk 的 temp*65536 一致）；temp_q<=0 取 argmax，
 * topk<=0 或 >50000 视为不截断。就绪时往 stderr 打一句"权重已载入"，chat_talk 靠它判定。
 *
 * 只做前向，不碰梯度。窗口就是 BP_CTX，超过窗口由调用方自己滑。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "lang.h"

static unsigned int g_rng = 20261227u;

static double rnd01(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return (double)(g_rng >> 8) / 16777216.0;
}

static unsigned char *slurp(const char *p, long *pn)
{
    FILE *f = fopen(p, "rb");
    unsigned char *b;
    long n;

    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    n = ftell(f);
    if (n <= 0) { fclose(f); return NULL; }
    rewind(f);
    b = (unsigned char *)malloc((size_t)n);
    if (!b) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    fclose(f);
    *pn = n;
    return b;
}

int main(int argc, char **argv)
{
    const char *state = argc > 1 ? argv[1] : NULL;
    int temp_q = argc > 2 ? atoi(argv[2]) : 0;
    int topk = argc > 3 ? atoi(argv[3]) : 0;
    unsigned short win[BP_CTX];
    float *logits;
    char line[8192];

    if (!state) {
        fprintf(stderr, "usage: std_chat <state> <temp_q> <topk>\n");
        return 1;
    }

    bp_init();
    bp_set_std(1);
    {
        long n = 0;
        unsigned char *b = slurp(state, &n);
        int ok;

        if (!b) {
            fprintf(stderr, "打不开 %s\n", state);
            return 1;
        }
        ok = bp_set(b, (mem_u32)n);
        free(b);
        if (!ok) {
            fprintf(stderr, "拒绝：只认新档（BP_MAGIC6），%s\n", state);
            return 1;
        }
    }

    logits = (float *)malloc(sizeof(float) * (size_t)BP_OUT);
    if (!logits) return 1;

    fprintf(stderr, "权重已载入 %s（%d 位置 / 词表 %d）\n", state, (int)BP_CTX, (int)BP_OUT);
    fflush(stderr);

    while (fgets(line, (int)sizeof line, stdin)) {
        char *p = line;
        int n = 0, i, base, next = 0, f;
        float best;

        while (*p == ' ' || *p == '\t') p++;
        if (*p == 0 || *p == '\n') continue;
        n = (int)strtol(p, &p, 10);
        if (n <= 0) {
            printf("0\n");
            fflush(stdout);
            continue;
        }
        if (n > (int)BP_CTX) n = (int)BP_CTX;

        for (i = 0; i < n; i++) {
            long v;

            while (*p == ' ' || *p == '\t') p++;
            if (*p == 0 || *p == '\n') break;
            v = strtol(p, &p, 10);
            if (v < 0) v = 0;
            if (v >= (long)BP_OUT) v = 0;
            win[i] = (unsigned short)v;
        }
        if (i == 0) {
            printf("0\n");
            fflush(stdout);
            continue;
        }
        for (; i < (int)BP_CTX; i++) win[i] = 0;

        base = n - 1;
        if (bps_forward(win, base, logits, (int)BP_OUT) != (int)BP_OUT) {
            printf("0\n");
            fflush(stdout);
            continue;
        }

        if (temp_q <= 0) {
            best = logits[0];
            for (f = 1; f < (int)BP_OUT; f++)
                if (logits[f] > best) { best = logits[f]; next = f; }
        } else {
            double temp = (double)temp_q / 65536.0;
            double mx = logits[0], cut = -1e30, sum = 0.0, r, acc = 0.0;
            int lim = (topk > 0 && topk < (int)BP_OUT) ? topk : 0;

            for (f = 1; f < (int)BP_OUT; f++)
                if ((double)logits[f] > mx) mx = (double)logits[f];

            if (lim) {
                /* 第 lim 大的那个值当门槛：扫 lim 遍，每遍取"比上一档小的最大值" */
                double hi = 1e30;
                int t, j;

                for (t = 0; t < lim; t++) {
                    double best2 = -1e30;

                    for (j = 0; j < (int)BP_OUT; j++)
                        if ((double)logits[j] < hi && (double)logits[j] > best2)
                            best2 = (double)logits[j];
                    hi = best2;
                }
                cut = hi;
            }

            for (f = 0; f < (int)BP_OUT; f++)
                if ((double)logits[f] >= cut)
                    sum += exp(((double)logits[f] - mx) / temp);
            r = rnd01() * sum;
            for (f = 0; f < (int)BP_OUT; f++) {
                if ((double)logits[f] < cut) continue;
                acc += exp(((double)logits[f] - mx) / temp);
                if (acc >= r) { next = f; break; }
            }
        }

        printf("%d\n", next);
        fflush(stdout);
    }
    free(logits);
    return 0;
}
