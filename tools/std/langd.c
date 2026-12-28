/*
 * 语言核的独立进程：按 gpt2 形状编（768/12/12/3072），一份权重一个脑子。
 *
 * 为什么单独一个 exe，而不是塞进 driver：
 *   - 一个进程只能有一套编译期形状。driver 是 ATT_DIM=128 / BP_HID=3328，
 *     gpt2 是 768/12/12，两套形状在同一个二进制里放不下，bp_set 会直接拒。
 *   - 全窗 64 位标准层前向在 CPU 上约 2.5 分钟，driver 的 10 Hz 主循环等不起；
 *     拆成进程，一问一答，主循环不必被它拖住。
 *   - 这也正是"权重被调用、器官外放"的形状：语言是一个能被别人调的服务。
 *
 * 用法：
 *   langd <state> [--vocab 词表.txt]
 *   一行一问，一行一答：
 *     问：{"ctx":[token id...]}      不足 64 个用 0 补齐，越界的 id 仍占位
 *     答：{"step":n,"ms":耗时,"h":[768 个数],"top":[{"i":id,"v":logit,"w":"词面"}]}
 *
 * 只前向：不建梯度块、不动权重。学习那条口子等这一层验通了再接，
 * 免得"前向没对齐"和"更新没对齐"两笔账混在一起查。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "lang.h"
#include "bpe.h"

static float *g_lg;          /* BP_OUT 个 logits */
static float *g_lh;          /* BP_EMB 维末层 h */
static char (*g_vtext)[24];  /* 词面，只给回包里的 w 用；没有就留空 */

static double now_ms(void)
{
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
#endif
}

/* 词表文件一行一个 token 的可见写法；读不到就不给 w，功能不受影响。 */
static int vocab_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    long sz;
    char *b, *p, *e;
    int n = 0;

    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > (64L << 20)) { fclose(f); return 0; }
    b = (char *)malloc((size_t)sz + 1);
    if (!b) { fclose(f); return 0; }
    if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); fclose(f); return 0; }
    fclose(f);
    b[sz] = 0;

    g_vtext = (char (*)[24])calloc((size_t)BP_VOCAB, 24);
    if (!g_vtext) { free(b); return 0; }
    p = b;
    e = b + sz;
    while (p < e && n < BP_VOCAB) {
        char *nl = memchr(p, '\n', (size_t)(e - p));
        size_t len = nl ? (size_t)(nl - p) : (size_t)(e - p);

        if (len > 0 && p[len - 1] == '\r')
            len--;
        if (len > 23) len = 23;
        memcpy(g_vtext[n], p, len);
        g_vtext[n][len] = 0;
        n++;
        if (!nl) break;
        p = nl + 1;
    }
    free(b);
    return n;
}

/* 前五：按 logits 降序插队，k 很小，直接插排。 */
static int top_from(const float *lg, int *ids, double *sc, int k)
{
    int i, m = 0, j;

    for (i = 0; i < BP_VOCAB; i++) {
        double v = (double)lg[i];

        if (m < k) {
            j = m;
            while (j > 0 && sc[j - 1] < v) {
                sc[j] = sc[j - 1];
                ids[j] = ids[j - 1];
                j--;
            }
            sc[j] = v;
            ids[j] = i;
            m++;
        } else if (v > sc[k - 1]) {
            j = k - 1;
            while (j > 0 && sc[j - 1] < v) {
                sc[j] = sc[j - 1];
                ids[j] = ids[j - 1];
                j--;
            }
            sc[j] = v;
            ids[j] = i;
        }
    }
    return m;
}

static void json_str(const char *s)
{
    putchar('"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;

        if (c == '"' || c == '\\') { putchar('\\'); putchar(c); }
        else if (c >= 0x20) putchar(c);
    }
    putchar('"');
}

/* 从一行 JSON 里把 "ctx":[a,b,c] 抓出来；抓不到就当空窗。 */
static int parse_ctx(const char *line, unsigned short *out, int cap)
{
    const char *p = strstr(line, "\"ctx\"");
    int n = 0;

    if (!p)
        return 0;
    p = strchr(p, '[');
    if (!p)
        return 0;
    p++;
    while (*p && *p != ']' && n < cap) {
        long v;

        while (*p == ' ' || *p == ',' || *p == '\n' || *p == '\r') p++;
        if (*p == ']' || !*p) break;
        v = strtol(p, (char **)&p, 10);
        if (v >= 0 && v < BP_VOCAB)
            out[n] = (unsigned short)v;
        else
            out[n] = 0;
        n++;
    }
    return n;
}

/* bpe_load 收的是 JSON 内容本身，不是路径；成功返回 0。 */
static int bpe_load_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    long sz;
    char *b;
    int rc;

    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return -1; }
    b = (char *)malloc((size_t)sz);
    if (!b) { fclose(f); return -1; }
    if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); fclose(f); return -1; }
    fclose(f);
    rc = bpe_load(b, (unsigned long)sz);
    free(b);
    return rc;
}

/* 从一行 JSON 里把 "text":"..." 抓出来（只认 UTF-8 原文，不处理 \u 转义）。 */
static int parse_text(const char *line, char *out, int cap)
{
    const char *p = strstr(line, "\"text\"");
    int n = 0;

    if (!p)
        return 0;
    p = strchr(p, ':');
    if (!p)
        return 0;
    p++;
    while (*p == ' ') p++;
    if (*p != '"')
        return 0;
    p++;
    while (*p && *p != '"' && n < cap - 1)
        out[n++] = *p++;
    out[n] = 0;
    return n;
}

/* ctx 是 n 个 token id（不足 64 补 0），回一行 JSON。 */
static void forward_once(const unsigned short *ctx, int n)
{
    unsigned short win[BP_CTX];
    int ids[5];
    double sc[5];
    double t0, t1;
    int i, m, d;

    for (i = 0; i < BP_CTX; i++)
        win[i] = (i < n) ? ctx[i] : (unsigned short)0;
    /* 短句只算真实长度，不把 <|endoftext|> 灌到 64 位——否则模型只学会预测空白。 */
    if (n < 1) n = 1;
    if (n > BP_CTX) n = BP_CTX;

    t0 = now_ms();
    if (bps_forward(win, n - 1, g_lg, BP_VOCAB) != BP_VOCAB) {
        printf("{\"err\":\"forward failed\"}\n");
        fflush(stdout);
        return;
    }
    bps_last_h(n - 1, g_lh, BP_VOCAB);
    t1 = now_ms();

    m = top_from(g_lg, ids, sc, 5);
    printf("{\"step\":%u,\"ms\":%.0f,\"h\":[", (unsigned)bp_steps(), t1 - t0);
    for (d = 0; d < BP_EMB; d++)
        printf("%s%.5f", d ? "," : "", (double)g_lh[d]);
    printf("],\"top\":[");
    for (i = 0; i < m; i++) {
        printf("%s{\"i\":%d,\"v\":%.4f,\"w\":", i ? "," : "", ids[i], sc[i]);
        if (g_vtext && ids[i] >= 0 && ids[i] < BP_VOCAB && g_vtext[ids[i]][0])
            json_str(g_vtext[ids[i]]);
        else
            printf("\"\"");
        printf("}");
    }
    printf("]}\n");
    fflush(stdout);
}

int main(int argc, char **argv)
{
    unsigned char *sb;
    long sn = 0;
    char line[8192];
    unsigned short ctx[BP_CTX];
    int i;

    if (argc < 2) {
        fprintf(stderr, "usage: langd <state> [--vocab 词表.txt]\n");
        return 2;
    }
    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--vocab") == 0 && i + 1 < argc)
            vocab_load(argv[++i]);
        else if (strcmp(argv[i], "--bpe") == 0 && i + 1 < argc) {
            if (bpe_load_file(argv[++i]) != 0)
                fprintf(stderr, "langd: 分词器 %s 没读懂\n", argv[i]);
            else
                fprintf(stderr, "langd: 分词器就位，%d 词 %d 合并\n",
                        bpe_size(), bpe_merges());
        }
    }

    g_lg = (float *)malloc(sizeof(float) * BP_VOCAB);
    g_lh = (float *)malloc(sizeof(float) * BP_VOCAB);
    if (!g_lg || !g_lh) {
        fprintf(stderr, "langd: 给 logits 与隐层留不出内存\n");
        return 1;
    }

    /* 顺序不能反：先只前向，再切标准层，bs_alloc 才跳过那 990 MB 梯度块。 */
    bp_forward_init_std();

    {
        FILE *f = fopen(argv[1], "rb");
        if (!f) { fprintf(stderr, "langd: 读不到 %s\n", argv[1]); return 1; }
        fseek(f, 0, SEEK_END);
        sn = ftell(f);
        fseek(f, 0, SEEK_SET);
        sb = (unsigned char *)malloc((size_t)sn);
        if (!sb) { fclose(f); return 1; }
        if (fread(sb, 1, (size_t)sn, f) != (size_t)sn) { fclose(f); return 1; }
        fclose(f);
    }
    if (!bp_set(sb, (mem_u32)sn)) {
        fprintf(stderr, "langd: state 被拒（%ld B）\n", sn);
        return 1;
    }
    free(sb);
    fprintf(stderr, "langd: 已装 %s（%ld B，步 %u，词表 %d 行）\n",
            argv[1], sn, (unsigned)bp_steps(), g_vtext ? BP_VOCAB : 0);

    while (fgets(line, sizeof line, stdin)) {
        char txt[6000];
        int nt = parse_text(line, txt, sizeof txt);

        if (nt > 0 && bpe_loaded()) {
            unsigned short ids[BP_CTX];
            int n = bpe_encode(txt, nt, ids, BP_CTX);

            fprintf(stderr, "langd: text %d B -> %d token\n", nt, n);
            forward_once(ids, n);
        } else {
            forward_once(ctx, parse_ctx(line, ctx, BP_CTX));
        }
    }
    return 0;
}
