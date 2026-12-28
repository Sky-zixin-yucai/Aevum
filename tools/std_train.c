/*
 * 标准层的 CPU 训练循环。
 *
 * 复用 lang.c 里同一份标准层（bps_run / bps_back / bps_apply），不另写模型：
 * 读 .state 或随机起、按窗取语料、逐窗整窗算损失、SGD 一步、定期落盘。
 *
 *   std_train <state|-> <corpus> <steps> <lr> [clip] [save_every] [out] [tok]
 *
 * 语料吃两种：`.u16` 是已切好的词元流（每 token 两个字节）；
 * 其余按 UTF-8 文本处理，先用内核侧 BPE 切一遍再训，
 * tokenizer.json 路径取最后一个参数，不给就用 dist 下那份。
 *
 * 这里的用途是把链路跑通并看损失降不降；GPU 那条腿还没接，先不假装它快。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "lang.h"
#include "bpe.h"
#include "base_family.h"

static unsigned int g_rng = 20261227u;

/* 文本语料编码后的 id 流；走 .u16 时保持为空。 */
static unsigned short *g_ids;
static long g_nids;

static unsigned int rnd(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return g_rng >> 8;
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

static int is_u16_name(const char *p)
{
    size_t l = strlen(p);

    return l > 4 && strcmp(p + l - 4, ".u16") == 0;
}

/* 文本 -> id 流：读 tokenizer.json 装进 BPE，再把整篇切一遍。 */
static int load_text_corpus(const char *path, const char *tok)
{
    long n = 0, tn = 0;
    unsigned char *b = slurp(path, &n);
    unsigned char *tj;
    long cap;
    int got;

    if (!b) {
        fprintf(stderr, "cannot read text %s\n", path);
        return 0;
    }
    tj = slurp(tok, &tn);
    if (!tj) {
        fprintf(stderr, "cannot read tokenizer %s\n", tok);
        free(b);
        return 0;
    }
    if (bpe_load((const char *)tj, (unsigned long)tn) != 0) {
        fprintf(stderr, "tokenizer rejected (%ld bytes)\n", tn);
        free(tj);
        free(b);
        return 0;
    }
    free(tj);

    cap = n;                            /* 每个字节最多出一个 token */
    g_ids = (unsigned short *)malloc((size_t)cap * sizeof(unsigned short));
    if (!g_ids) {
        free(b);
        return 0;
    }
    got = bpe_encode((const char *)b, (int)n, g_ids, (int)cap);
    free(b);
    if (got <= 0) {
        fprintf(stderr, "encode failed: %d\n", got);
        free(g_ids);
        g_ids = 0;
        return 0;
    }
    g_nids = got;
    printf("text ok: %ld bytes -> %ld tokens (vocab %d, merges %d)\n",
           n, g_nids, bpe_size(), bpe_merges());
    if (g_nids <= BP_CTX) {
        fprintf(stderr, "text too short: %ld tokens, need > %d\n", g_nids, BP_CTX);
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    const char *state = argc > 1 ? argv[1] : "-";
    const char *corpus = argc > 2 ? argv[2] : NULL;
    long steps = argc > 3 ? atol(argv[3]) : 200;
    double lr = argc > 4 ? atof(argv[4]) : 0.01;
    double clip = argc > 5 ? atof(argv[5]) : 1.0;
    long save_every = argc > 6 ? atol(argv[6]) : 0;
    const char *out = argc > 7 ? argv[7] : "std_out";
    const char *tok = (argc > 8 && strcmp(argv[8], "-") != 0) ? argv[8] : NULL;
    char vocab[512];
    unsigned short ctx[BP_CTX];
    FILE *fp = NULL;
    long ntok = 0;
    long i;
    double acc = 0.0;
    int seen = 0;

    if (!corpus) {
        fprintf(stderr, "usage: std_train <state|-> <corpus> <steps> <lr> "
                        "[clip] [save_every] [out] [tokenizer.json]\n");
        return 1;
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

    bp_init();
    bp_set_std(1);

    if (strcmp(state, "-") != 0) {
        long n = 0;
        unsigned char *b = slurp(state, &n);

        if (!b) { fprintf(stderr, "cannot read state %s\n", state); return 1; }
        if (!bp_set(b, (mem_u32)n)) {
            fprintf(stderr, "state rejected (%ld bytes): 只认新档（BP_MAGIC6）\n", n);
            free(b);
            return 1;
        }
        free(b);
        printf("loaded %s (%ld bytes)\n", state, n);
    } else {
        printf("fresh init\n");
    }

    if (is_u16_name(corpus)) {
        fp = fopen(corpus, "rb");
        if (!fp) { fprintf(stderr, "cannot read corpus\n"); return 1; }
        if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return 1; }
        ntok = ftell(fp) / 2;
        if (ntok <= BP_CTX) {
            fprintf(stderr, "corpus too short: %ld tokens\n", ntok);
            fclose(fp);
            return 1;
        }
    } else if (!load_text_corpus(corpus, tok)) {
        return 1;
    }

    double base_loss = 0.0;     /* 基线：跟得慢，千分之二（与 lang.c 成熟度那段的基线同口径） */
    int base_set = 0;

    for (i = 0; i < steps; i++) {
        long off;
        double loss;
        int adv = 0;

        if (g_ids) {
            off = (long)(rnd() % (unsigned)(g_nids - BP_CTX));
            memcpy(ctx, g_ids + off, sizeof ctx);
        } else {
            off = (long)(rnd() % (unsigned)(ntok - BP_CTX));
            if (fseek(fp, off * 2, SEEK_SET) != 0) break;
            if (fread(ctx, sizeof(unsigned short), BP_CTX, fp) != (size_t)BP_CTX) break;
        }

        bps_grad_zero();
        /*
         * win=1 = 整窗交叉熵（窗口内每一位都当一次答案，内部自己 shift）。
         * 曾经试过 win=0 单点、base=BP_CTX-2：那是把 base 当"用第几位预测"，
         * 但这一层还拿 ctx[base] 当输入末位，等于错开一位，loss 直接回到 10.9。
         */
        loss = bps_back_step(ctx, BP_CTX - 1, ctx[BP_CTX - 1], 1);
        /*
         * adv = 这一批比基线好还是差。基线跟得慢（千分之二）：
         * 好一批就让被推过的格长一分成熟度，差一批就退一半 ——
         * 用得久、吃过甜头的那几格自己变硬，之后专家/路由再推也推不动它。
         */
        if (base_set) {
            adv = (loss < base_loss) ? 1 : ((loss > base_loss) ? -1 : 0);
        }
        (void)bps_apply(lr, clip, adv);
        if (!base_set) {
            base_loss = loss;
            base_set = 1;
        } else {
            base_loss = base_loss * 0.998 + loss * 0.002;
        }

        acc += loss;
        seen++;
        if ((i + 1) % 20 == 0 || i == 0) {
            printf("step %ld  loss %.6f  lr %.5f\n", i + 1, acc / (double)seen, lr);
            acc = 0.0;
            seen = 0;
        }
        if (save_every > 0 && (i + 1) % save_every == 0) {
            unsigned n = bp_size();
            unsigned char *b = (unsigned char *)calloc(1, n);
            char name[512];

            if (!b) { fprintf(stderr, "saved 不了：calloc %u B 失败\n", n); break; }
            {
                unsigned got = bp_get(b, n);

                if (got != n) {
                    fprintf(stderr, "saved 不了：bp_get 只给了 %u B，该给 %u B\n", got, n);
                    free(b);
                    break;
                }
            }
            {
                FILE *o;

                snprintf(name, sizeof(name), "%s_%05ld.state", out, i + 1);
                o = fopen(name, "wb");
                if (!o) {
                    fprintf(stderr, "saved 不了：开不了 %s\n", name);
                    free(b);
                    break;
                }
                fwrite(b, 1, n, o);
                fclose(o);
                printf("saved %s (%u B, 含容器头)\n", name, n);
            }
            free(b);
        }
    }
    if (fp) fclose(fp);

    if (save_every <= 0) {
        unsigned n = bp_size();
        unsigned char *b = (unsigned char *)calloc(1, n);
        unsigned got;

        if (!b) {
            fprintf(stderr, "saved 不了：calloc %u B 失败\n", n);
            return 1;
        }
        got = bp_get(b, n);
        if (got != n) {
            /* 静默失败最贵：这里以前什么都不说，于是"跑完了但没文件"被当成正常。 */
            fprintf(stderr, "saved 不了：bp_get 只给了 %u B，该给 %u B\n", got, n);
            free(b);
            return 1;
        }
        {
            char name[512];
            FILE *o;

            snprintf(name, sizeof(name), "%s.state", out);
            o = fopen(name, "wb");
            if (!o) { fprintf(stderr, "saved 不了：开不了 %s\n", name); free(b); return 1; }
            fwrite(b, 1, n, o);
            fclose(o);
            printf("saved %s (%u B, 含容器头)\n", name, n);
        }
        free(b);
    }
    return 0;
}
