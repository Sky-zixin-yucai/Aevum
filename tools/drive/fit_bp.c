/*
 * 字节级语言训练器：读 jsonl 的 text 字段，滑动窗口喂 bp，
 * 跑完按温度采样往下写。只管数据与流程，网络本身在 common/skill/bp.c。
 *
 *   fit_bp --data <jsonl> --model <file> --steps N [--gen N] [--temp Q] [--topk K]
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mem_types.h"
#include "bp.h"

static unsigned char g_win[BP_CTX];
static unsigned int g_fill;
static long long g_loss;
static unsigned int g_cnt;
static unsigned int g_max;
static unsigned int g_step;
static unsigned int g_gen;
static int g_temp = 58982;   /* 0.9 */
static unsigned int g_topk = 40u;
static unsigned int g_probe;
static unsigned int g_skip;
static int g_span = 1;
static double g_pa, g_pb, g_pc;
static unsigned int g_pn;
static unsigned int g_pseed = 20261207u;

/* 单个窗口的 -ln p(目标)。bp_forward 给的是 Q20 的 logit，先除回实数再 softmax。 */
#define PROBE_ONE 1048576.0   /* Q20 的 1.0 */

static double loss_of(const unsigned char *w, unsigned char c)
{
    const mem_fx *s = bp_forward(w);
    double mx = (double)s[0] / PROBE_ONE;
    double sum = 0.0;
    double p;
    int i;

    for (i = 1; i < 256; i++) {
        double v = (double)s[i] / PROBE_ONE;

        if (v > mx)
            mx = v;
    }
    for (i = 0; i < 256; i++)
        sum += exp((double)s[i] / PROBE_ONE - mx);
    p = exp((double)s[c] / PROBE_ONE - mx) / sum;
    if (p < 1e-12)
        p = 1e-12;
    return -log(p);
}

/*
 * 窗口里到底有多少信息真的在用：同一目标下，
 * 原窗口 / 只留末 8 字节 / 只留末 1 字节，三者的 -ln p 差多少。
 * 差得少就说明模型基本只认最后一个字节。
 */
static void probe_one(unsigned char c)
{
    unsigned char t[BP_CTX];
    unsigned int i;

    g_pa += loss_of(g_win, c);
    memcpy(t, g_win, BP_CTX);
    for (i = 0; i + 8 < BP_CTX; i++) {
        g_pseed = g_pseed * 1103515245u + 12345u;
        t[i] = (unsigned char)(g_pseed >> 16);
    }
    g_pb += loss_of(t, c);
    for (i = 0; i + 1 < BP_CTX; i++) {
        g_pseed = g_pseed * 1103515245u + 12345u;
        t[i] = (unsigned char)(g_pseed >> 16);
    }
    g_pc += loss_of(t, c);
    g_pn++;
}

/*
 * 只取 "text": 后面的字符串。JSON 里的 \u 转义按码位还原成 UTF-8，
 * 其余反斜杠转义按一位字节放回——语料里主要是引号和换行。
 */
/*
 * 一个字节进窗口的唯一入口：先填满，再用历史预测它，
 * 最后把它挪到窗口末尾。utf-8 转义与原文都走这里，避免两套位移逻辑。
 */
static void emit(unsigned char c)
{
    if (g_fill < BP_CTX) {
        g_win[g_fill++] = c;
        return;
    }
    if (g_skip) {
        g_skip--;
        memmove(g_win, g_win + 1, BP_CTX - 1);
        g_win[BP_CTX - 1] = c;
        return;
    }
    if (g_probe) {
        if (g_pn < g_probe)
            probe_one(c);
    } else {
        /*
         * 一窗多题：窗里末尾 span 位各猜一次下一位，各自的目标就在窗口里，
         * 末位的目标还没进窗，用刚到的这个字节。前向只做一次。
         */
        if (g_span > 1) {
            unsigned char tg[BP_CTX];
            int k;

            if (g_span > (int)BP_CTX - 8)
                g_span = (int)BP_CTX - 8;
            for (k = 0; k < g_span; k++) {
                int base = (int)BP_CTX - g_span + k;

                tg[k] = (base + 1 < (int)BP_CTX) ? g_win[base + 1] : c;
            }
            g_loss += bp_train_span(g_win, tg, g_span);
        } else {
            g_loss += bp_train(g_win, c);
        }
        g_cnt++;
        g_step++;
        if ((g_step % 2000u) == 0u) {
            fprintf(stderr, "%u,%lld,%u\n", g_step,
                    g_cnt ? g_loss / (long long)g_cnt : 0, bp_steps());
            g_loss = 0;
            g_cnt = 0;
        }
    }
    memmove(g_win, g_win + 1, BP_CTX - 1);
    g_win[BP_CTX - 1] = c;
}

static void feed(const char *line)
{
    const char *p = strstr(line, "\"text\":");
    unsigned int n = 0;

    if (!p)
        return;
    p += 7;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p != '"')
        return;
    p++;
    while (*p && *p != '"' && (g_probe ? (g_pn < g_probe) : (g_step < g_max))) {
        unsigned char c;

        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'u' && p[1] && p[2] && p[3] && p[4]) {
                unsigned int v = 0;
                int i;
                int ok = 1;

                for (i = 0; i < 4; i++) {
                    char h = p[1 + i];

                    v <<= 4;
                    if (h >= '0' && h <= '9')
                        v |= (unsigned int)(h - '0');
                    else if (h >= 'a' && h <= 'f')
                        v |= (unsigned int)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F')
                        v |= (unsigned int)(h - 'A' + 10);
                    else {
                        ok = 0;
                        break;
                    }
                }
                p += 5;
                if (!ok)
                    continue;
                /* 码位还原成 UTF-8，低字节顺序进窗口，和语料原文一致。 */
                if (v < 0x80u) {
                    emit((unsigned char)v);
                    n++;
                } else if (v < 0x800u) {
                    emit((unsigned char)(0xC0u | (v >> 6)));
                    emit((unsigned char)(0x80u | (v & 0x3Fu)));
                    n += 2;
                } else {
                    emit((unsigned char)(0xE0u | (v >> 12)));
                    emit((unsigned char)(0x80u | ((v >> 6) & 0x3Fu)));
                    emit((unsigned char)(0x80u | (v & 0x3Fu)));
                    n += 3;
                }
                continue;
            }
            switch (*p) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case '/': c = '/'; break;
            default: c = (unsigned char)*p; break;
            }
            p++;
        } else {
            c = (unsigned char)*p;
            p++;
        }
        /*
         * 窗口必须是时间顺序，且不含目标：先拿历史猜 c，猜完再把 c 挪进去。
         * 环形缓冲的下标循环会让物理顺序和时间顺序错开，模型看到的是乱码。
         */
        emit(c);
    }
    (void)n;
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

/* 只把上下文塞进窗口，不训练。空窗补的是零字节，不是空格。 */
static void prime(const char *s)
{
    size_t n = strlen(s);
    size_t k = 0;

    if (!n)
        return;
    /*
     * 窗口只有一百二十八个字节，短上下文一走完，前面剩的全是零字节，
     * 模型看到的是"一百多个空字符接一句话"，等于没给上下文。
     * 把这句话重复填满整个窗口，窗口里就全是真字节。
     */
    while (g_fill < BP_CTX) {
        g_win[g_fill++] = (unsigned char)s[k % n];
        k++;
    }
}

/*
 * 拿窗口里最后一个字当引子，一个字节一个字节往下写。
 * 新字节必须推进窗口末尾，和训练那边同一套顺序；
 * 早先用环形下标直接覆盖最旧一格，窗口顺序被打乱，
 * 模型看到的不是历史，生成必然是乱码。
 */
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
    size_t cap = (size_t)n + 8;

    buf = (unsigned char *)malloc(cap);
    if (!buf)
        return;
    for (k = 0; k < n; k++) {
        const mem_fx *s = bp_forward(g_win);
        unsigned int b = bp_pick(s, g_temp, g_topk);

        buf[used++] = (unsigned char)b;
        memmove(g_win, g_win + 1, BP_CTX - 1);
        g_win[BP_CTX - 1] = (unsigned char)b;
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
    const char *data = NULL;
    const char *model = NULL;
    const char *prompt = NULL;
    const char *outpath = NULL;
    char line[1 << 20];
    FILE *fp;
    int i;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--data") && i + 1 < argc)
            data = argv[++i];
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
        else if (!strcmp(argv[i], "--probe") && i + 1 < argc)
            g_probe = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--skip") && i + 1 < argc)
            g_skip = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--span") && i + 1 < argc)
            g_span = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--prompt") && i + 1 < argc)
            prompt = argv[++i];
        else if (!strcmp(argv[i], "--out") && i + 1 < argc)
            outpath = argv[++i];
    }
    if (!model) {
        fprintf(stderr, "need --model\n");
        return 1;
    }
    bp_init();
    if (load_model(model))
        fprintf(stderr, "loaded: %s\n", model);
    else if (!g_max) {
        fprintf(stderr, "no model and no --steps\n");
        return 1;
    }
    if (g_probe) {
        if (!data) {
            fprintf(stderr, "probe needs --data\n");
            return 1;
        }
        fp = fopen(data, "r");
        if (!fp) {
            fprintf(stderr, "cannot open %s\n", data);
            return 1;
        }
        while (g_pn < g_probe && fgets(line, sizeof line, fp))
            feed(line);
        fclose(fp);
        if (g_pn) {
            /* 同一窗口、同一目标，前向算的和训练算的必须一样，否则必有一边读错了状态。 */
            double fw = loss_of(g_win, g_win[0]);
            int tr = bp_train(g_win, g_win[0]);

            fprintf(stderr, "probe %u: full=%.3f past8=%.3f last1=%.3f\n",
                    g_pn, g_pa / g_pn, g_pb / g_pn, g_pc / g_pn);
            fprintf(stderr, "selfcheck: forward=%.3f train=%.3f\n", fw, tr / 1000.0);
        }
        return 0;
    }
    if (g_max && data) {
        fp = fopen(data, "r");
        if (!fp) {
            fprintf(stderr, "cannot open %s\n", data);
            return 1;
        }
        while (g_step < g_max && fgets(line, sizeof line, fp))
            feed(line);
        fclose(fp);
        if (!save_model(model))
            fprintf(stderr, "cannot write %s\n", model);
        else
            fprintf(stderr, "saved: %s (%u bytes, %u steps)\n",
                    model, bp_size(), g_step);
    }
    if (g_gen) {
        if (prompt)
            prime(prompt);
        gen_text(g_gen, outpath);
    }
    return 0;
}
