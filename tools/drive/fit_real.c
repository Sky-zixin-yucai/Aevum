/*
 * 真实语料上的拟合：不编数据，命令行给路径，程序自己读。
 * 数据怎么变成"抽象向量"：文本按字节流切开，每 17 个字节构成一个向量，
 * 目标是下一组 17 个字节。也就是说它学的是"下一段字节长什么样"——
 * 自监督，不需要任何人工标签，和语言模型预测下一个 token 是同一个形状。
 *
 * 用法：
 *   fit_real --data <文件> [--steps N] [--batch N] [--units N] [--width N]
 * 路径只从命令行来，代码里不写死任何位置。
 * 输出 CSV 到 stdout：step,train,test,units
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "act.h"

#define DIM 17

static unsigned int g_width = DIM;
static unsigned int g_units;
static unsigned int g_batch = 1u;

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

static mem_fx g_prev[DIM];
static mem_fx g_cur[DIM];
static unsigned int g_fill;
static int g_have_prev;
static unsigned int g_steps_done;
static unsigned int g_max_steps;

static mem_fx g_tx[16][DIM];
static mem_fx g_ty[16][DIM];
static unsigned int g_test_n;
static unsigned int g_seed_n;

static long g_train_err;
static unsigned int g_train_cnt;

static void eval_test(struct act_out *out);

static void take_vec(void)
{
    unsigned int i;

    if (g_seed_n < 16u) {
        /* 头 16 条当固定测试集，训练不碰它们 */
        for (i = 0; i < DIM; i++)
            g_tx[g_seed_n][i] = g_cur[i];
        if (g_seed_n > 0u)
            for (i = 0; i < DIM; i++)
                g_ty[g_seed_n - 1u][i] = g_cur[i];
        g_seed_n++;
        if (g_seed_n == 16u)
            g_test_n = 15u;
        memcpy(g_prev, g_cur, sizeof g_prev);
        g_have_prev = 1;
        return;
    }
    if (g_have_prev && g_steps_done < g_max_steps) {
        struct act_out out;
        const mem_fx *y;
        long e = 0;

        act_set_target(g_cur, DIM);
        act_step(g_prev, &out);
        y = act_out_vec();
        for (i = 0; i < DIM; i++) {
            long d = (long)g_cur[i] - (long)y[i];

            e += d < 0 ? -d : d;
        }
        g_train_err += e;
        g_train_cnt++;
        g_steps_done++;
        if (g_steps_done % 2000u == 0u) {
            long te = 0;

            eval_test(&out);
            for (i = 0; i < g_test_n; i++) {
                unsigned int j;

                act_clear_target();
                act_step(g_tx[i], &out);
                y = act_out_vec();
                for (j = 0; j < DIM; j++) {
                    long d = (long)g_ty[i][j] - (long)y[j];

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
    memcpy(g_prev, g_cur, sizeof g_prev);
    g_have_prev = 1;
}

static void eval_test(struct act_out *out)
{
    (void)out;
}

static void on_byte(unsigned char c)
{
    if (g_steps_done >= g_max_steps)
        return;
    g_cur[g_fill] = (mem_fx)(((int)c - 128) * 256);
    g_fill++;
    if (g_fill == DIM) {
        g_fill = 0;
        take_vec();
    }
}

int main(int argc, char **argv)
{
    const char *path = NULL;
    static char line[262144];
    FILE *fp;
    int i;

    g_max_steps = 40000u;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--data") && i + 1 < argc)
            path = argv[++i];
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
        fprintf(stderr, "usage: fit_real --data <path> [--steps N] [--batch N] "
                        "[--units N]\n");
        return 2;
    }
    fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "cannot open: %s\n", path);
        return 1;
    }
    act_init();
    if (!act_set_width(g_width))
        return 1;
    act_set_units(g_units);
    act_set_ugrow(g_units == 0u);
    act_set_batch(g_batch);
    printf("step,train,test,units\n");
    while (g_steps_done < g_max_steps && fgets(line, sizeof line, fp))
        feed_line(line, on_byte);
    fclose(fp);
    return 0;
}

