/*
 * 文本进、文本出：标准层 + 内核侧 BPE 的最小生成器。
 *
 *   std_say <state|-> <tokenizer.json> <text|file.txt> [gen] [temp]
 *
 * 把入参用 BPE 切成 id 灌进 64 位窗，贪心（temp<=0）或按温度采样生成 gen 个 token，
 * 再把整段 id 解回文本。用途是证明这条链"别人给一句话，我们能自己接一句"。
 *
 * temp=0 时每步取 argmax，结果可复现；temp>0 用固定种子采样。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "lang.h"
#include "bpe.h"
#include "base_family.h"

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
    const char *state = argc > 1 ? argv[1] : "-";
    const char *tok = (argc > 2 && strcmp(argv[2], "-") != 0) ? argv[2] : NULL;
    char vocab[512];
    const char *text = argc > 3 ? argv[3] : "Hello";
    int gen = argc > 4 ? atoi(argv[4]) : 24;
    double temp = argc > 5 ? atof(argv[5]) : 0.0;
    unsigned short win[BP_CTX];
    unsigned short *ids;
    float *logits;
    double *prob = NULL;
    unsigned char *tj, *tx;
    long tn = 0, txlen = 0;
    int got, total, i, j, cap, cur = 0, base = 0;

    bp_init();
    bp_set_std(1);

    if (strcmp(state, "-") != 0) {
        long n = 0;
        unsigned char *b = slurp(state, &n);

        if (!b) {
            fprintf(stderr, "cannot read state %s\n", state);
            return 1;
        }
        if (!bp_set(b, (mem_u32)n)) {
            fprintf(stderr, "state rejected (%ld bytes): 只认新档（BP_MAGIC6）\n", n);
            free(b);
            return 1;
        }
        free(b);
        printf("loaded %s (%ld bytes)\n", state, n);
    } else {
        printf("fresh init（没读权重，输出只可能是噪声）\n");
    }

    /* 词表是器官，与主件同名派生：<主件>.vocab。没有这份才退回 dist 下那份。 */
    if (!tok) {
        if (strcmp(state, "-") != 0 &&
            mem_vocab(vocab, sizeof vocab, state) == 0) {
            FILE *probe = fopen(vocab, "rb");

            if (probe) {
                fclose(probe);
                tok = vocab;
            }
        }
        if (!tok)
            tok = "dist\\corpus\\bpe50257\\tokenizer.json";
    }

    printf("vocab %s\n", tok);
    fflush(stdout);
    tj = slurp(tok, &tn);
    if (!tj) {
        fprintf(stderr, "cannot read tokenizer %s\n", tok);
        return 1;
    }
    if (bpe_load((const char *)tj, (unsigned long)tn) != 0) {
        fprintf(stderr, "tokenizer rejected (%ld bytes)\n", tn);
        free(tj);
        return 1;
    }
    free(tj);

    tx = slurp(text, &txlen);
    if (!tx) {                          /* 不是文件就当字面句子 */
        txlen = (long)strlen(text);
        tx = (unsigned char *)malloc((size_t)txlen);
        if (!tx) return 1;
        memcpy(tx, text, (size_t)txlen);
    }
    if (txlen <= 0) {
        fprintf(stderr, "empty input\n");
        free(tx);
        return 1;
    }

    cap = (int)txlen + gen + (int)BP_CTX;
    ids = (unsigned short *)malloc((size_t)cap * sizeof(unsigned short));
    if (!ids) { free(tx); return 1; }
    got = bpe_encode((const char *)tx, (int)txlen, ids, (int)txlen);
    free(tx);
    if (got <= 0) {
        fprintf(stderr, "encode failed: %d\n", got);
        free(ids);
        return 1;
    }
    total = got;

    printf("tokenizer: vocab %d  merges %d\n", bpe_size(), bpe_merges());
    printf("in : %s\n", text);
    printf("ids: %d tokens, tail =", got);
    for (i = got > 8 ? got - 8 : 0; i < got; i++)
        printf(" %u", ids[i]);
    printf("\n");

    /*
     * 灌窗：从位置 0 开始贴。位置表是按"第几个字"学的，前面塞一堆 eos
     * 会让位置语义整个错位（实测 gpt2 权重会吐乱码）。
     */
    for (i = 0; i < (int)BP_CTX; i++) win[i] = 0;
    {
        int start = total > (int)BP_CTX ? total - (int)BP_CTX : 0;

        cur = total - start;
        for (i = start; i < total; i++) win[i - start] = ids[i];
    }
    base = cur - 1;

    logits = (float *)malloc(sizeof(float) * (size_t)BP_OUT);
    if (!logits) { free(ids); return 1; }
    if (temp > 0.0) {
        prob = (double *)malloc(sizeof(double) * (size_t)BP_OUT);
        if (!prob) { free(logits); free(ids); return 1; }
    }

    for (j = 0; j < gen; j++) {
        int next = 0, f;

        if (bps_forward(win, base, logits, (int)BP_OUT) != (int)BP_OUT) {
            fprintf(stderr, "forward failed\n");
            break;
        }
        if (temp <= 0.0) {
            float best = logits[0];

            for (f = 1; f < (int)BP_OUT; f++)
                if (logits[f] > best) { best = logits[f]; next = f; }
        } else {
            double mx = (double)logits[0], sum = 0.0, r;

            for (f = 1; f < (int)BP_OUT; f++)
                if ((double)logits[f] > mx) mx = (double)logits[f];
            for (f = 0; f < (int)BP_OUT; f++) {
                prob[f] = exp(((double)logits[f] - mx) / temp);
                sum += prob[f];
            }
            r = rnd01() * sum;
            for (f = 0; f < (int)BP_OUT; f++) {
                r -= prob[f];
                if (r <= 0.0) { next = f; break; }
            }
        }
        if (next == 0) {                /* endoftext：停 */
            printf("hit eos at %d\n", j);
            break;
        }
        if (getenv("BP_SAY_ID")) fprintf(stderr, "%u ", next);
        ids[total++] = (unsigned short)next;
        if (cur < (int)BP_CTX) {        /* 窗还没满：往右长，位置跟着走 */
            win[cur++] = (unsigned short)next;
            base = cur - 1;
        } else {                        /* 满了才滑窗，位置从 0 重排（已知偏差） */
            memmove(win, win + 1, sizeof win - sizeof win[0]);
            win[BP_CTX - 1] = (unsigned short)next;
            base = (int)BP_CTX - 1;
        }
    }

    {
        int n = total * 8 + 64;
        char *out = (char *)malloc((size_t)n);
        int w;

        if (!out) { free(logits); free(prob); free(ids); return 1; }
        w = bpe_decode(ids, total, out, n);
        if (w < 0) {
            fprintf(stderr, "decode failed: %d\n", w);
        } else {
            printf("gen: %d tokens\n", total - got);
            printf("out: ");
            fwrite(out, 1, (size_t)w, stdout);
            putchar('\n');
        }
        free(out);
    }

    free(logits);
    free(prob);
    free(ids);
    return 0;
}
