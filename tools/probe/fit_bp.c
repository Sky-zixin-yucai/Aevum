/*
 * 字符级语言训练器：读 uint16 的 id 流，滑动窗口喂 bp，跑完按温度采样往下写。
 * 字表由语料统计得来，这里只管数据与流程，网络本身在 common/skill/bp.c。
 *
 *   fit_bp --ids <u16> --vocab <txt> --model <file> --steps N
 *          [--gen N] [--temp F] [--topk K] [--probe N] [--skip M] [--span K]
 *          [--prompt "文本"] [--out <路径>]
 *
 * 一个 id 就是一整个字，不再是三个字节。模型每一拍猜的是一个字，
 * 输出四零九六路，第二名往后才有意义。
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base_types.h"
#include "lang_bg.h"
#include "lang.h"
#include "stream.h"

#define PROBE_ONE 1048576.0   /* Q20 的 1.0 */

static stream g_st;                      /* 流式语料，不整份进内存 */
static unsigned short g_bw[BP_CTX + 1];  /* 一次取一个窗口加目标 */
static bg *g_bgt;

/* 表是外部的，钩子只负责把这张表递给网络 */
static void bg_hook(const unsigned short *ctx, int base, mem_fx *out)
{
    bg_bias(g_bgt, ctx, base, out);
}
static size_t g_n;
static unsigned short g_win[BP_CTX];
static unsigned int g_gen;
static int g_nopen;          /* 1 = 关掉禁重复，看裸模型本来会怎么绕 */
static int g_temp = 58982;   /* 0.9 */
static unsigned int g_topk = 40u;
static unsigned int g_probe;
static size_t g_skip;
static int g_span = 1;
static int g_par = 1;
static double g_pa, g_pb, g_pc;
static unsigned int g_pn;
static unsigned int g_seed = 20261207u;
static unsigned int g_max;
static unsigned int g_step;
static long long g_loss;
static unsigned int g_cnt;
static size_t g_off;
static unsigned int g_cp[BP_VOCAB];
static int g_vocab_n;

static unsigned int rnd32(void)
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return g_seed >> 8;
}

static size_t utf8_dec(const unsigned char *s, size_t n, unsigned int *cp)
{
    unsigned char c;

    if (!n) {
        *cp = 0xFFFD;
        return 0;
    }
    c = s[0];
    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    if ((c & 0xE0) == 0xC0 && n >= 2) {
        *cp = ((unsigned int)(c & 0x1F) << 6) | (unsigned int)(s[1] & 0x3F);
        return 2;
    }
    if ((c & 0xF0) == 0xE0 && n >= 3) {
        *cp = ((unsigned int)(c & 0x0F) << 12) |
              ((unsigned int)(s[1] & 0x3F) << 6) | (unsigned int)(s[2] & 0x3F);
        return 3;
    }
    if ((c & 0xF8) == 0xF0 && n >= 4) {
        *cp = ((unsigned int)(c & 0x07) << 18) |
              ((unsigned int)(s[1] & 0x3F) << 12) |
              ((unsigned int)(s[2] & 0x3F) << 6) | (unsigned int)(s[3] & 0x3F);
        return 4;
    }
    *cp = 0xFFFD;
    return 1;
}

static size_t utf8_enc(unsigned int cp, unsigned char *o)
{
    if (cp < 0x80) {
        o[0] = (unsigned char)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = (unsigned char)(0xC0 | (cp >> 6));
        o[1] = (unsigned char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (unsigned char)(0xE0 | (cp >> 12));
        o[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (unsigned char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (unsigned char)(0xF0 | (cp >> 18));
    o[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (unsigned char)(0x80 | (cp & 0x3F));
    return 4;
}

static int cp_to_id(unsigned int cp)
{
    int i;

    for (i = 0; i < g_vocab_n; i++)
        if (g_cp[i] == cp)
            return i;
    return BP_UNK;
}

static int load_vocab(const char *path)
{
    FILE *fp = fopen(path, "rb");
    unsigned char *buf;
    long n;
    size_t i = 0;

    g_vocab_n = 0;
    if (!fp)
        return 0;
    fseek(fp, 0, SEEK_END);
    n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (n <= 0) {
        fclose(fp);
        return 0;
    }
    buf = (unsigned char *)malloc((size_t)n);
    if (!buf) {
        fclose(fp);
        return 0;
    }
    if (fread(buf, 1, (size_t)n, fp) != (size_t)n) {
        free(buf);
        fclose(fp);
        return 0;
    }
    fclose(fp);
    while (i < (size_t)n && g_vocab_n < BP_UNK) {
        unsigned int cp;
        size_t k = utf8_dec(buf + i, (size_t)n - i, &cp);

        if (!k)
            break;
        g_cp[g_vocab_n++] = cp;
        i += k;
    }
    free(buf);
    return g_vocab_n;
}

static int load_ids(const char *path)
{
    /*
     * 整份读进来的时代结束了：语料上 G，一个文件两三千兆，读进内存
     * 只是把问题推迟给虚拟内存。改成流式，缓冲一块、用完再读下一块，
     * 内存恒定，文件多大都一样。
     */
    if (!st_open(&g_st, path, (size_t)1 << 20))
        return 0;
    g_n = st_total(&g_st);
    return g_n > 0;
}

static int load_model(const char *path)
{
    FILE *fp = fopen(path, "rb");
    long n;
    void *buf;
    int ok;

    if (!fp)
        return 0;
    fseek(fp, 0, SEEK_END);
    n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (n <= 0) {
        fclose(fp);
        return 0;
    }
    buf = malloc((size_t)n);
    if (!buf) {
        fclose(fp);
        return 0;
    }
    if (fread(buf, 1, (size_t)n, fp) != (size_t)n) {
        free(buf);
        fclose(fp);
        return 0;
    }
    fclose(fp);
    ok = bp_set(buf, (mem_u32)n);
    free(buf);
    return ok;
}

static int save_model(const char *path)
{
    mem_u32 n = bp_size();
    void *buf = malloc(n);
    FILE *fp;
    mem_u32 got;

    if (!buf)
        return 0;
    got = bp_get(buf, n);
    fp = got ? fopen(path, "wb") : NULL;
    if (!fp) {
        free(buf);
        return 0;
    }
    fwrite(buf, 1, got, fp);
    fclose(fp);
    free(buf);
    return 1;
}

static double loss_of(const unsigned short *w, unsigned int c)
{
    const mem_fx *s = bp_forward(w);
    double mx = (double)s[0] / PROBE_ONE;
    double sum = 0.0;
    double p;
    int i;

    for (i = 1; i < BP_OUT; i++) {
        double v = (double)s[i] / PROBE_ONE;

        if (v > mx)
            mx = v;
    }
    for (i = 0; i < BP_OUT; i++)
        sum += exp((double)s[i] / PROBE_ONE - mx);
    p = exp((double)s[c] / PROBE_ONE - mx) / sum;
    if (p < 1e-12)
        p = 1e-12;
    return -log(p);
}

/*
 * 窗口里到底有多少信息真的在用：同一目标下，
 * 原窗口 / 只留末 8 字 / 只留末 1 字，三者的 -ln p 差多少。
 * 差得少就说明模型基本只认最后一个字。
 */
static void probe_one(const unsigned short *w, unsigned int c)
{
    unsigned short t[BP_CTX];
    unsigned int i;

    g_pa += loss_of(w, c);
    memcpy(t, w, sizeof t);
    for (i = 0; i + 8 < BP_CTX; i++)
        t[i] = (unsigned short)(rnd32() % (unsigned int)BP_UNK);
    g_pb += loss_of(t, c);
    for (i = 0; i + 1 < BP_CTX; i++)
        t[i] = (unsigned short)(rnd32() % (unsigned int)BP_UNK);
    g_pc += loss_of(t, c);
    g_pn++;
}

static int train_once(void)
{
    size_t off;
    int span = g_span > 0 ? g_span : 1;

    if (g_n < (size_t)BP_CTX + 2)
        return 0;
    /*
     * 顺序走，不随机抽窗。随机抽等于每一步看一段毫不相干的话，
     * 模型只能记住"这个窗口里的答案"，相邻窗口学不到同一条规律；
     * 实测八万步训练段 5.5、留出 8.5，纯背样本。顺序走一步挪一个字，
     * 同一个短语会在几十个窗口里反复出现，先验才压得住。
     */
    /*
     * 分块走：一段五百字连续，走完跳到别处。
     * 纯顺序只覆盖开头几万字，留出比训练高 1.6 nat，等于背样本；
     * 纯随机相邻窗口毫无相干，只能学报频。折中是块内连续、块间跳。
     */
    /*
     * 块内两千字连续，块间跳到语料别处。
     * 纯顺序跑三十万步只是把开头那一段背下来：训练段掉到二点三 nat，
     * 一跳到别的段立刻弹回五 nat，留出更是七点九，比字频还差。
     */
    if (!g_off || (g_step % 2000u) == 0u) {
        size_t room = g_n - (size_t)BP_CTX - 1;

        g_off = (size_t)(rnd32() % (unsigned int)(room ? room : 1));
    }
    off = g_off++;
    if (off + (size_t)BP_CTX + 1 > g_n)
        g_off = 0;
    if (!st_take(&g_st, off, g_bw, (size_t)BP_CTX + 1))
        return 0;
    memcpy(g_win, g_bw, (size_t)BP_CTX * sizeof(unsigned short));
    if (span > 1) {
        unsigned short tg[BP_CTX];
        int k;

        if (span > BP_CTX - 8)
            span = BP_CTX - 8;
        for (k = 0; k < span; k++)
            tg[k] = g_bw[BP_CTX - span + k + 1];
        return bp_train_span(g_win, tg, span);
    }
    return bp_train(g_win, g_bw[BP_CTX]);
}

/*
 * 一批并行：攒 n 个连续窗口，交给 bp_train_par 一次跑完。
 * 块内连续、块间跳的规则和单步那条一样，换了并行不该换取样方式。
 */
static unsigned short g_bctx[64 * BP_CTX];
static unsigned short g_btg[64];

static int train_batch(int n)
{
    int k;

    if (n > 64)
        n = 64;
    for (k = 0; k < n; k++) {
        size_t off;

        off = g_off++;
        if (off + (size_t)BP_CTX + 1 > g_n)
            g_off = 0;
        if (!st_take(&g_st, off, g_bw, (size_t)BP_CTX + 1))
            return 0;
        memcpy(g_bctx + (size_t)k * BP_CTX, g_bw,
               (size_t)BP_CTX * sizeof(unsigned short));
        g_btg[k] = g_bw[BP_CTX];
    }
    return bp_train_par(g_bctx, g_btg, n);
}

/* 只把上下文塞进窗口，不训练。短上下文重复填满，不留零 id。 */
static void prime(const char *s)
{
    const unsigned char *b = (const unsigned char *)s;
    size_t n = strlen(s);
    size_t i = 0;
    size_t w = 0;

    if (!n)
        return;
    while (w < BP_CTX) {
        unsigned int cp;
        size_t k;

        if (i >= n)
            i = 0;
        k = utf8_dec(b + i, n - i, &cp);
        if (!k)
            break;
        i += k;
        { unsigned int id0 = cp_to_id(cp); if (id0 >= BP_VOCAB) id0 = BP_UNK; g_win[w++] = (unsigned short)id0; }
    }
}

/*
 * 生成的字节不靠 shell 重定向落地。cmd 与 PowerShell 的重定向语法不一样，
 * 少写一个符号状态行就混进结果，或者干脆没写出文件。这里自己写。
 * 落 .txt 时带 BOM，记事本双击就能认成 UTF-8；落别的后缀就是裸字节。
 */
static void gen_text(unsigned int n, const char *outpath)
{
    unsigned char *buf;
    size_t used = 0;
    unsigned int k;
    size_t cap = (size_t)n * 4 + 8;

    buf = (unsigned char *)malloc(cap);
    if (!buf)
        return;
    unsigned short recent[16];
    int rn = 0;

    for (k = 0; k < n; k++) {
        const mem_fx *s = bp_forward(g_win);
        mem_fx *sc = (mem_fx *)malloc(sizeof(mem_fx) * BP_OUT);
        unsigned int id;
        int j;

        /*
         * 最近十六个字里出现过的，分数先压四 nat 再采。
         * 贪心在字级必然踩进两三个字的小环——模型只认得"上一个字"，
         * 一路取第一名就会"企业的企业的"。这不是给模型加规则，
         * 是把"同一个字不许马上再来"这条解码约束摆到采样之前。
         */
        memcpy(sc, s, sizeof(mem_fx) * BP_OUT);
        if (!g_nopen)
            for (j = 0; j < (rn < 16 ? rn : 16); j++)
            sc[recent[j]] -= (mem_fx)(4 * 1048576);
        id = bp_pick(sc, g_temp, g_topk);
        recent[rn % 16] = (unsigned short)id;
        rn++;
        unsigned int cp;

        if (id == (unsigned int)BP_UNK)
            cp = 0x25A1u;   /* 未知位印成空心方块，别让它伪装成合法字 */
        else if (id < (unsigned int)g_vocab_n)
            cp = g_cp[id];
        else
            cp = 0xFFFD;

        used += utf8_enc(cp, buf + used);
        memmove(g_win, g_win + 1, (size_t)(BP_CTX - 1) * sizeof(unsigned short));
        g_win[BP_CTX - 1] = (unsigned short)id;
    }
    if (outpath) {
        FILE *fp = fopen(outpath, "wb");

        if (fp) {
            size_t len = strlen(outpath);
            int txt = len > 4 && !strcmp(outpath + len - 4, ".txt");

            if (txt) {
                fputc(0xEF, fp);
                fputc(0xBB, fp);
                fputc(0xBF, fp);
            }
            fwrite(buf, 1, used, fp);
            fclose(fp);
            fprintf(stderr, "wrote: %s (%u bytes)\n", outpath, (unsigned int)used);
        } else {
            fprintf(stderr, "cannot write %s\n", outpath);
        }
    } else {
        fwrite(buf, 1, used, stdout);
        fflush(stdout);
    }
    free(buf);
}

int main(int argc, char **argv)
{
    const char *ids = NULL;
    const char *vocab = NULL;
    const char *model = NULL;
    const char *prompt = NULL;
    const char *pfile = NULL;
    const char *outpath = NULL;
    const char *bgp = NULL;
    const char *bgmake = NULL;
    int i;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--ids") && i + 1 < argc)
            ids = argv[++i];
        else if (!strcmp(argv[i], "--vocab") && i + 1 < argc)
            vocab = argv[++i];
        else if (!strcmp(argv[i], "--model") && i + 1 < argc)
            model = argv[++i];
        else if (!strcmp(argv[i], "--steps") && i + 1 < argc)
            g_max = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--gen") && i + 1 < argc)
            g_gen = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--temp") && i + 1 < argc)
            g_temp = (int)(atof(argv[++i]) * 65536.0);
        else if (!strcmp(argv[i], "--topk") && i + 1 < argc)
            g_topk = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--diag"))
            bp_set_diag(1);
        else if (!strcmp(argv[i], "--nopen"))
            g_nopen = 1;
        else if (!strcmp(argv[i], "--exam"))
            bp_set_exam(1);
        else if (!strcmp(argv[i], "--noatt"))
            bp_set_noatt(1);
        else if (!strcmp(argv[i], "--probe") && i + 1 < argc)
            g_probe = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--skip") && i + 1 < argc)
            g_skip = (size_t)strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--span") && i + 1 < argc)
            g_span = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--par") && i + 1 < argc)
            g_par = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--batch") && i + 1 < argc)
            bp_set_batch(atoi(argv[++i]));
        else if (!strcmp(argv[i], "--prompt") && i + 1 < argc)
            prompt = argv[++i];
        else if (!strcmp(argv[i], "--promptfile") && i + 1 < argc)
            pfile = argv[++i];
        else if (!strcmp(argv[i], "--bgt") && i + 1 < argc)
            bp_set_oscale(atof(argv[++i]));
        else if (!strcmp(argv[i], "--bgw") && i + 1 < argc)
            bg_set_weight(atof(argv[++i]));
        else if (!strcmp(argv[i], "--bg") && i + 1 < argc)
            bgp = argv[++i];
        else if (!strcmp(argv[i], "--bgmake") && i + 1 < argc)
            bgmake = argv[++i];
        else if (!strcmp(argv[i], "--out") && i + 1 < argc)
            outpath = argv[++i];
    }
    if (!model) {
        fprintf(stderr, "need --model\n");
        return 1;
    }
    if (!vocab || !load_vocab(vocab)) {
        fprintf(stderr, "need --vocab <字表>\n");
        return 1;
    }
    fprintf(stderr, "vocab: %d 字\n", g_vocab_n);
    bp_init();
    if (load_model(model))
        fprintf(stderr, "loaded: %s\n", model);
    else if (!g_max) {
        fprintf(stderr, "no model and no --steps\n");
        return 1;
    }
    if ((g_max || g_probe) && !ids) {
        fprintf(stderr, "need --ids\n");
        return 1;
    }
    if (ids && !load_ids(ids)) {
        fprintf(stderr, "cannot open %s\n", ids);
        return 1;
    }
    fprintf(stderr, "ids: %zu\n", g_n);
    /*
     * 建表只用前半段：留出探针取在语料尾部，拿它建表等于把答案抄进卷子。
     */
    if (bgmake) {
        bg *t = bg_new(BP_VOCAB);
        size_t use = g_n < 50000000u ? g_n : 50000000u;
        unsigned short *tmp =
            (unsigned short *)malloc(use * sizeof(unsigned short));

        if (!t || !tmp || !st_take(&g_st, 0, tmp, use) ||
            !bg_build(t, tmp, use, BP_VOCAB) || !bg_save(t, bgmake)) {
            free(tmp);
            fprintf(stderr, "bg build failed\n");
            return 1;
        }
        free(tmp);
        fprintf(stderr, "bg built: %s (%zu 字对)\n", bgmake, use);
        bg_free(t);
    }
    if (bgp) {
        g_bgt = bg_load(bgp);
        if (!g_bgt || bg_vocab(g_bgt) != BP_VOCAB) {
            fprintf(stderr, "bg bad: %s\\n", bgp);
            return 1;
        }
        bp_set_bias(bg_hook);
        fprintf(stderr, "bg loaded: %s\\n", bgp);
    }
    g_off = g_skip;
    if (g_probe) {
        size_t off = g_skip;
        size_t last = g_skip;
        unsigned int n = 0;

        while (n < g_probe && off + (size_t)BP_CTX + 1 <= g_n) {
            if (!st_take(&g_st, off, g_bw, (size_t)BP_CTX + 1))
                break;
            memcpy(g_win, g_bw, (size_t)BP_CTX * sizeof(unsigned short));
            probe_one(g_win, g_bw[BP_CTX]);
            last = off;
            off++;
            n++;
        }
        if (g_pn) {
            /* 同一窗口、同一目标，前向算的和训练算的必须一样。 */
            double fw = loss_of(g_win, (unsigned int)g_bw[BP_CTX]);
            int tr = bp_train(g_win, (unsigned int)g_bw[BP_CTX]);

            fprintf(stderr, "probe %u: full=%.3f past8=%.3f last1=%.3f\n",
                    g_pn, g_pa / g_pn, g_pb / g_pn, g_pc / g_pn);
            fprintf(stderr, "selfcheck: forward=%.3f train=%.3f\n", fw, tr / 1000.0);
        }
        bp_stats();
        return 0;
    }
    if (g_max) {
        clock_t t0 = clock();

        if (g_par > 1) {
            while (g_step < g_max) {
                unsigned int take = (unsigned int)g_par;

                if (g_step + take > g_max)
                    take = g_max - g_step;
                g_loss += train_batch((int)take);
                g_step += take;
                g_cnt += take;
                if (g_cnt >= 2000u) {
                    fprintf(stderr, "%u,%lld,%u,%d\n", g_step,
                            g_loss / (long long)g_cnt, bp_steps(),
                            (int)(bp_score_mean() + 0.5));
                    g_loss = 0;
                    g_cnt = 0;
                }
            }
        } else {
            while (g_step < g_max) {
                g_loss += train_once();
                g_step++;
                g_cnt++;
                if ((g_step % 2000u) == 0u) {
                    fprintf(stderr, "%u,%lld,%u,%d\n", g_step,
                            g_loss / (long long)g_cnt, bp_steps(),
                            (int)(bp_score_mean() + 0.5));
                    g_loss = 0;
                    g_cnt = 0;
                }
            }
        }
        fprintf(stderr, "train %.1f s, %.0f step/s\n",
                (double)(clock() - t0) / CLOCKS_PER_SEC,
                (double)g_step / ((double)(clock() - t0) / CLOCKS_PER_SEC + 1e-9));
        if (!save_model(model))
            fprintf(stderr, "cannot write %s\n", model);
        else
            fprintf(stderr, "saved: %s (%u bytes, %u steps)\n", model, bp_size(),
                    g_step);
    }
    if (g_gen) {
        /*
         * 命令行传中文一定会坏：Windows 给 exe 的是 ANSI，程序按 UTF-8 解，
         * 每个汉字都解成替换字，全落 UNK。所以起句从文件读，文件按 UTF-8 写。
         */
        if (pfile) {
            FILE *pf = fopen(pfile, "rb");
            static char pbuf[8192];

            if (pf) {
                size_t got = fread(pbuf, 1, sizeof pbuf - 1, pf);

                pbuf[got] = 0;
                fclose(pf);
                prompt = pbuf;
            }
        }
        if (prompt)
            prime(prompt);
        gen_text(g_gen, outpath);
    }
    return 0;
}
