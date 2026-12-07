/*
 * 真实语料上的拟合：不编数据，命令行给路径，程序自己读。
 * 数据怎么变成"抽象向量"：文本按字节流切开，每 --dim 个字节构成一个向量，
 * 目标是下一组同样多的字节。也就是说它学的是"下一段字节长什么样"——
 * 自监督，不需要任何人工标签。
 *
 * 一个模型训到底：--model 指向的那份文件存在就接着它往下训，训完再写回去。
 * 维度可以变——变大的那次，旧维原样搬、新维从零学。
 *
 * 用法：
 *   fit_real --data <文件> [--model <文件>] [--dim N] [--steps N]
 *            [--batch N] [--units N] [--width N]
 * 路径只从命令行来，代码里不写死任何位置。--model 默认当前目录 model.act。
 * 输出 CSV 到 stdout：step,train,test,units
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "act.h"

#define TEST_N 15

static unsigned int g_dim;   /* 0：没指定，跟着模型走 */
static unsigned int g_width; /* 0：没指定，等于输入维 */
static unsigned int g_units;
static unsigned int g_batch = 1u;
static const char *g_model = "model.act";

/* 一行里取出 text 字段的内容，逐字节喂给回调。 */
typedef void (*byte_fn)(unsigned char c);

static long feed_line(char *line, byte_fn fn)
{
    char *p = strstr(line, "\"text\":");
    long n = 0;

    if (!p)
        return 0;
    p = strchr(p, '"');
    if (!p)
        return 0;
    p++;
    while (*p && !(*p == '"' && (p[1] == ',' || p[1] == '}' || p[1] == 0))) {
        if (*p == '\\' && p[1]) {
            /* 转义序列：\n \t \" \\ \uXXXX 都当普通字节流的一部分处理 */
            p++;
            if (*p == 'u' && p[1] && p[2] && p[3] && p[4]) {
                unsigned int v = 0;
                int k;

                for (k = 0; k < 4; k++) {
                    char c = p[1 + k];

                    v <<= 4;
                    if (c >= '0' && c <= '9')
                        v |= (unsigned int)(c - '0');
                    else if (c >= 'a' && c <= 'f')
                        v |= (unsigned int)(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F')
                        v |= (unsigned int)(c - 'A' + 10);
                }
                p += 5;
                /* 只留低字节：够用且不引入编码层 */
                fn((unsigned char)(v & 0xffu));
                n++;
                continue;
            }
            fn((unsigned char)*p);
            n++;
            p++;
            continue;
        }
        fn((unsigned char)*p);
        n++;
        p++;
    }
    return n;
}

static mem_fx *g_prev;
static mem_fx *g_cur;
static unsigned int g_fill;
static int g_have_prev;
static unsigned int g_steps_done;
static unsigned int g_max_steps;

static mem_fx *g_tx; /* TEST_N * dim */
static mem_fx *g_ty;
static unsigned int g_test_n;
static unsigned int g_seed_n;

static long g_train_err;
static unsigned int g_train_cnt;

static void take_vec(void)
{
    unsigned int i;
    unsigned int dim = act_nin_of();

    if (g_seed_n < 16u) {
        /* 头 16 条当固定测试集，训练不碰它们 */
        for (i = 0; i < dim; i++)
            g_tx[(size_t)g_seed_n * dim + i] = g_cur[i];
        if (g_seed_n > 0u)
            for (i = 0; i < dim; i++)
                g_ty[(size_t)(g_seed_n - 1u) * dim + i] = g_cur[i];
        g_seed_n++;
        if (g_seed_n == 16u)
            g_test_n = TEST_N;
        for (i = 0; i < dim; i++)
            g_prev[i] = g_cur[i];
        g_have_prev = 1;
        return;
    }
    if (g_have_prev && g_steps_done < g_max_steps) {
        struct act_out out;
        const mem_fx *y;
        long e = 0;

        act_set_target(g_cur, dim);
        act_step(g_prev, &out);
        y = act_out_vec();
        for (i = 0; i < dim; i++) {
            long d = (long)g_cur[i] - (long)y[i];

            e += d < 0 ? -d : d;
        }
        g_train_err += e;
        g_train_cnt++;
        g_steps_done++;
        if (g_steps_done % 2000u == 0u) {
            long te = 0;

            act_clear_target();
            for (i = 0; i < g_test_n; i++) {
                unsigned int j;
                const mem_fx *tx = &g_tx[(size_t)i * dim];
                const mem_fx *ty = &g_ty[(size_t)i * dim];

                act_step(tx, &out);
                y = act_out_vec();
                for (j = 0; j < dim; j++) {
                    long d = (long)ty[j] - (long)y[j];

                    te += d < 0 ? -d : d;
                }
            }
            printf("%u,%ld,%ld,%u\n", g_steps_done,
                   g_train_cnt ? g_train_err / (long)g_train_cnt : 0,
                   g_test_n ? te / (long)g_test_n : 0, act_units());
            fflush(stdout);
            g_train_err = 0;
            g_train_cnt = 0;
        }
    }
    for (i = 0; i < dim; i++)
        g_prev[i] = g_cur[i];
    g_have_prev = 1;
}

static void on_byte(unsigned char c)
{
    if (g_steps_done >= g_max_steps)
        return;
    g_cur[g_fill] = (mem_fx)(((int)c - 128) * 256);
    g_fill++;
    if (g_fill == act_nin_of()) {
        g_fill = 0;
        take_vec();
    }
}

static int load_model(const char *path)
{
    FILE *fp = fopen(path, "rb");
    long n;
    void *buf;
    int ok;

    if (!fp)
        return 0;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return 0;
    }
    n = ftell(fp);
    if (n <= 0 || fseek(fp, 0, SEEK_SET) != 0) {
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
    ok = act_blob_set(buf, (mem_u32)n);
    free(buf);
    return ok;
}

static int save_model(const char *path)
{
    mem_u32 n = act_blob_size();
    void *buf = malloc(n);
    FILE *fp;
    mem_u32 got;

    if (!buf)
        return 0;
    got = act_blob_get(buf, n);
    if (!got) {
        free(buf);
        return 0;
    }
    fp = fopen(path, "wb");
    if (!fp) {
        free(buf);
        return 0;
    }
    if (fwrite(buf, 1, got, fp) != got) {
        fclose(fp);
        free(buf);
        return 0;
    }
    fclose(fp);
    free(buf);
    return 1;
}

int main(int argc, char **argv)
{
    const char *path = NULL;
    static char line[262144];
    FILE *fp;
    int i;
    int loaded = 0;
    unsigned int dim;
    unsigned int width;

    g_max_steps = 40000u;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--data") && i + 1 < argc)
            path = argv[++i];
        else if (!strcmp(argv[i], "--model") && i + 1 < argc)
            g_model = argv[++i];
        else if (!strcmp(argv[i], "--dim") && i + 1 < argc)
            g_dim = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--steps") && i + 1 < argc)
            g_max_steps = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--batch") && i + 1 < argc)
            g_batch = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--units") && i + 1 < argc)
            g_units = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--width") && i + 1 < argc)
            g_width = (unsigned int)atoi(argv[++i]);
    }
    if (!path) {
        fprintf(stderr, "usage: fit_real --data <path> [--model <file>] "
                        "[--dim N] [--steps N] [--batch N] [--units N]\n");
        return 2;
    }
    fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "cannot open: %s\n", path);
        return 1;
    }
    act_init();
    if (g_model && load_model(g_model)) {
        loaded = 1;
        fprintf(stderr, "model: %s (%u dim, %u out, %u units, %u steps)\n",
                g_model, act_nin_of(), act_width(), act_units(), act_steps());
    }
    /* 命令行要的维数和盘上的不一样就改：旧维接着用，新维从零学。 */
    dim = g_dim ? g_dim : (loaded ? act_nin_of() : 17u);
    if (!act_set_in(dim)) {
        fprintf(stderr, "cannot set dim %u\n", dim);
        return 1;
    }
    width = g_width ? g_width : dim;
    if (width != act_width() && !act_set_width(width)) {
        fprintf(stderr, "cannot set width %u\n", width);
        return 1;
    }
    if (!loaded) {
        act_set_units(g_units);
        act_set_ugrow(g_units == 0u);
    }
    act_set_batch(g_batch);

    dim = act_nin_of();
    g_prev = (mem_fx *)calloc(dim, sizeof(mem_fx));
    g_cur = (mem_fx *)calloc(dim, sizeof(mem_fx));
    g_tx = (mem_fx *)calloc((size_t)16u * dim, sizeof(mem_fx));
    g_ty = (mem_fx *)calloc((size_t)16u * dim, sizeof(mem_fx));
    if (!g_prev || !g_cur || !g_tx || !g_ty) {
        fprintf(stderr, "out of memory for dim %u\n", dim);
        return 1;
    }
    printf("step,train,test,units\n");
    fflush(stdout);
    while (g_steps_done < g_max_steps && fgets(line, sizeof line, fp))
        feed_line(line, on_byte);
    fclose(fp);
    if (!save_model(g_model))
        fprintf(stderr, "cannot write model: %s\n", g_model);
    else
        fprintf(stderr, "saved: %s (total %u steps)\n", g_model, act_steps());
    return 0;
}
