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

#include "apply_act.h"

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

/* 一个窗口的误差和会超过 2^31：这里必须是 64 位，win64 的 long 只有 32 位。 */
static long long g_train_err;
static unsigned int g_train_cnt;

/*
 * 训练观测：每 100 步留一份"模型当时看到的输入 + 这一拍的误差"，
 * 给 3D 观察台看数据在特征空间里怎么铺开、专家落在哪。只采样，不参与训练。
 */
#define DUMP_MAX 1200
static mem_fx *g_samp;
static mem_fx *g_samp_ev;
static long g_samp_err[DUMP_MAX];
static mem_u32 g_samp_step[DUMP_MAX];
static unsigned int g_samp_n;
static const char *g_dump;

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
        if (g_dump && g_steps_done % 100u == 0u && g_samp_n < DUMP_MAX) {
            for (i = 0; i < dim; i++) {
                long d = (long)g_cur[i] - (long)act_out_vec()[i];

                g_samp[(size_t)g_samp_n * dim + i] = g_prev[i];
                g_samp_ev[(size_t)g_samp_n * dim + i] =
                        (mem_fx)(d < 0 ? -d : d);
            }
            g_samp_err[g_samp_n] = e;
            g_samp_step[g_samp_n] = g_steps_done;
            g_samp_n++;
        }
        if (g_steps_done % 2000u == 0u) {
            long long te = 0;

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
            printf("%u,%lld,%lld,%u\n", g_steps_done,
                   g_train_cnt ? g_train_err / (long long)g_train_cnt : 0,
                   g_test_n ? te / (long long)g_test_n : 0, act_units());
            fflush(stdout);
            g_train_err = 0;
            g_train_cnt = 0;
        }
    }
    for (i = 0; i < dim; i++)
        g_prev[i] = g_cur[i];
    g_have_prev = 1;
}

/*
 * 逐字节模式：输入是紧挨着的 --dim 个字节，目标只有一个字节。
 * 整段模式让模型一次吐出 256 个值，每个值都得靠同一段上文猜，
 * 它能给的最优答案就是这段上文的平均值——误差下不去是这个目标定的，
 * 不是模型不行。换成一次猜一个字节，上文是 256 个真实字节，任务才有解。
 */
static mem_fx *g_ring;
static unsigned int g_ring_n;
static int g_byte_mode;
static unsigned int g_onehot;
static int g_cls;
static unsigned int g_cls_label;
static const char *g_seedcar;
static unsigned int g_gen;
static int g_probe;
static mem_fx g_tgt0;

static void take_byte(void)
{
    unsigned int i;
    unsigned int dim = act_nin_of();
    struct act_out out;
    long e = 0;
    const mem_fx *y;

    if (g_seed_n < 16u) {
        for (i = 0; i < dim; i++)
            g_tx[(size_t)g_seed_n * dim + i] = g_cur[i];
        if (g_seed_n > 0u)
            g_ty[g_seed_n - 1u] = g_tgt0;
        g_seed_n++;
        if (g_seed_n == 16u)
            g_test_n = TEST_N;
        return;
    }
    act_set_target(&g_tgt0, 1u);
    act_step(g_cur, &out);
    y = act_out_vec();
    {
        long d = (long)g_tgt0 - (long)y[0];

        e = d < 0 ? -d : d;
    }
    g_train_err += e;
    g_train_cnt++;
    g_steps_done++;
    if (g_dump && g_steps_done % 100u == 0u && g_samp_n < DUMP_MAX) {
        for (i = 0; i < dim; i++) {
            g_samp[(size_t)g_samp_n * dim + i] = g_cur[i];
            g_samp_ev[(size_t)g_samp_n * dim + i] = 0;
        }
        g_samp_ev[(size_t)g_samp_n * dim] = (mem_fx)e;
        g_samp_err[g_samp_n] = e;
        g_samp_step[g_samp_n] = g_steps_done;
        g_samp_n++;
    }
    if (g_steps_done % 2000u == 0u) {
        long long te = 0;

        /*
         * 测试要带目标前向。清掉目标再 step，模型会进探索态往输出里加噪声，
         * 那样量到的是噪声不是水平。15 个样本顺带学一下，相对两千步可忽略。
         */
        for (i = 0; i < g_test_n; i++) {
            const mem_fx *tx = &g_tx[(size_t)i * dim];

            act_set_target(&g_ty[i], 1u);
            act_step(tx, &out);
            y = act_out_vec();
            {
                long d = (long)g_ty[i] - (long)y[0];

                te += d < 0 ? -d : d;
            }
        }
        act_clear_target();
        printf("%u,%lld,%lld,%u\n", g_steps_done,
               g_train_cnt ? g_train_err / (long long)g_train_cnt : 0,
               g_test_n ? te / (long long)g_test_n : 0, act_units());
        fflush(stdout);
        g_train_err = 0;
        g_train_cnt = 0;
    }
}

/*
 * 分类模式：目标是"下一个字节是哪一个"，输出 256 路分数，报万分比错分率。
 * 回归那版让 138 和 139 在数值上相邻，分类版没有这个假设。
 */
static void take_cls(void)
{
    unsigned int dim = act_nin_of();
    struct act_out out;
    unsigned int i;

    if (g_seed_n < 16u) {
        for (i = 0; i < dim; i++)
            g_tx[(size_t)g_seed_n * dim + i] = g_cur[i];
        if (g_seed_n > 0u)
            g_ty[g_seed_n - 1u] = (mem_fx)g_cls_label;
        g_seed_n++;
        if (g_seed_n == 16u)
            g_test_n = TEST_N;
        return;
    }
    act_set_label(g_cls_label);
    act_step(g_cur, &out);
    {
        const mem_fx *y = act_out_vec();
        unsigned int best = 0u;

        for (i = 1; i < act_width(); i++)
            if (y[i] > y[best])
                best = i;
        g_train_err += (best == g_cls_label) ? 0 : 10000;
    }
    g_train_cnt++;
    g_steps_done++;
    if (g_steps_done % 2000u == 0u) {
        long long te = 0;

        for (i = 0; i < g_test_n; i++) {
            const mem_fx *tx = &g_tx[(size_t)i * dim];
            const mem_fx *y;
            unsigned int best = 0u;
            unsigned int j;

            act_set_label((mem_u32)g_ty[i]);
            act_step(tx, &out);
            y = act_out_vec();
            for (j = 1; j < act_width(); j++)
                if (y[j] > y[best])
                    best = j;
            te += (best == (unsigned int)g_ty[i]) ? 0 : 10000;
        }
        act_clear_label();
        if (g_gen)
            fprintf(stderr, "%u,%lld,%lld,%u\n", g_steps_done,
                    g_train_cnt ? g_train_err / (long long)g_train_cnt : 0,
                    g_test_n ? te / (long long)g_test_n : 0, act_units());
        else {
            printf("%u,%lld,%lld,%u\n", g_steps_done,
                   g_train_cnt ? g_train_err / (long long)g_train_cnt : 0,
                   g_test_n ? te / (long long)g_test_n : 0, act_units());
            fflush(stdout);
        }
        g_train_err = 0;
        g_train_cnt = 0;
    }
}

/*
 * 从小车权重起步：车那份 .act 是 36 个整数的纯文本（2 类 × 17 维 + 2 偏置），
 * 直接读进来铺到当前输出的前两类、前十七维，其余留零。
 * 车学的是"看见什么该怎么动"，和"看字节猜下一字节"不是同一个任务，
 * 能带过来的只是同一套结构的起始姿态，不是知识。
 */
static int seed_car(const char *path)
{
    FILE *fp = fopen(path, "r");
    long v[64];
    int n = 0;
    int k;
    unsigned int i;
    mem_fx *w;
    mem_fx *b;

    if (!fp) {
        fprintf(stderr, "seedcar: cannot open %s\n", path);
        return 0;
    }
    while (n < 64 && fscanf(fp, "%ld", &v[n]) == 1)
        n++;
    fclose(fp);
    if (n < 36) {
        fprintf(stderr, "seedcar: %s has %d numbers, need 36\n", path, n);
        return 0;
    }
    w = act_w();
    b = act_b();
    for (k = 0; k < 2; k++) {
        for (i = 0; i < 17u; i++)
            w[(size_t)k * act_nin_of() + i] = (mem_fx)v[k * 17 + i];
        b[k] = (mem_fx)v[34 + k];
    }
    fprintf(stderr, "seedcar: %s 的前 2 类 × 17 维已铺进输出层\n", path);
    return 1;
}

/* 生成：拿最后 w 个字节当上下文，取分数最高的那一类，喂回去，接着猜。 */
static void gen_text(unsigned int n)
{
    unsigned int w = g_onehot;
    struct act_out out;
    unsigned int i;
    unsigned int j;
    unsigned int k;

    if (!w || !g_ring || !g_byte_mode) {
        fprintf(stderr, "gen: needs --byte --onehot\n");
        return;
    }
    for (k = 0; k < n; k++) {
        const mem_fx *y;
        unsigned int best = 0u;
        unsigned char b;

        for (i = 0; i < w; i++) {
            unsigned int c = (unsigned int)g_ring[(g_ring_n - w + i) % w];
            mem_fx *row = &g_cur[(size_t)i * 256u];

            for (j = 0; j < 256u; j++)
                row[j] = (mem_fx)(j == c ? 32768 : -32768);
        }
        act_clear_label();
        act_step(g_cur, &out);
        y = act_out_vec();
        for (j = 1; j < act_width(); j++)
            if (y[j] > y[best])
                best = j;
        b = (unsigned char)best;
        fputc((int)b, stdout);
        g_ring[g_ring_n % w] = (mem_fx)b;
        g_ring_n++;
    }
    fflush(stdout);
}

/* 探针：拿存下来的前十六个窗口，看模型到底给每一类多少分。 */
static void probe(void)
{
    unsigned int k;
    unsigned int j;

    for (k = 0; k < g_test_n && k < 16u; k++) {
        const mem_fx *tx = &g_tx[(size_t)k * act_nin_of()];
        struct act_out out;
        const mem_fx *y;
        unsigned int b = 0u;
        mem_fx hi = 0;
        mem_fx sec = 0;

        act_clear_label();
        act_step(tx, &out);
        y = act_out_vec();
        for (j = 1; j < act_width(); j++)
            if (y[j] > y[b])
                b = j;
        hi = y[b];
        for (j = 0; j < act_width(); j++)
            if (j != b && y[j] > sec)
                sec = y[j];
        fprintf(stderr, "probe %2u argmax=0x%02X(%3u) hi=%ld sec=%ld truth=0x%02X %s\n",
                k, b, b, (long)hi, (long)sec,
                (unsigned int)g_ty[k], (b == (unsigned int)g_ty[k]) ? "ok" : "MISS");
    }
}

static void on_byte_byte(unsigned char c){
    unsigned int dim = act_nin_of();
    unsigned int i;
    mem_fx v = (mem_fx)(((int)c - 128) * 256);

    if (g_steps_done >= g_max_steps || !g_ring)
        return;
    /*
     * one-hot 展开：窗口里每个历史字节占 256 个输入位，落在哪个值就点亮哪一位。
     * 用原始字节数值当输入，线性层只能把"这个位置的值 138"当成一个数去做加权，
     * 138 和 139 在它眼里是相邻的；而相邻字节根本不是相邻含义。摊成一位一位的
     * 指示量，每个位置每种字节都是一张独立的表项，n-gram 才学得进去。
     */
    if (g_onehot) {
        unsigned int w = g_onehot;

        /*
         * 目标是"下一个字节"，它绝不能出现在窗口里。先拿已读的历史拼窗口、
         * 猜这一拍，猜完才把 c 推进 ring——顺序颠倒就成了抄窗口末位。
         */
        if (g_ring_n < w) {
            g_ring[g_ring_n % w] = (mem_fx)c;
            g_ring_n++;
            return;
        }
        for (i = 0; i < w; i++) {
            unsigned int b = (unsigned int)g_ring[(g_ring_n - w + i) % w];
            unsigned int j;
            mem_fx *row = &g_cur[(size_t)i * 256u];

            for (j = 0; j < 256u; j++)
                row[j] = (mem_fx)(j == b ? 32768 : -32768);
        }
        g_tgt0 = v;
        g_cls_label = c;
        if (g_cls)
            take_cls();
        else
            take_byte();
        g_ring[g_ring_n % w] = (mem_fx)c;
        g_ring_n++;
        return;
    }
    g_ring[g_ring_n % dim] = v;
    g_ring_n++;
    if (g_ring_n <= dim)
        return;
    for (i = 0; i < dim; i++)
        g_cur[i] = g_ring[(g_ring_n - dim + i) % dim];
    g_tgt0 = v;
    g_cls_label = c;
    if (g_cls)
        take_cls();
    else
        take_byte();
}

static void on_byte(unsigned char c)
{
    if (g_byte_mode) {
        on_byte_byte(c);
        return;
    }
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

/* 把这一轮观测摊成 JSON：样本点、专家原型、各自计数。观察台只读这个文件。 */
static void dump_model(const char *path)
{
    FILE *fp;
    unsigned int dim = act_nin_of();
    unsigned int nout = act_width();
    mem_u32 nexp = act_experts();
    mem_u32 rec = act_expert_rec();
    mem_fx *ex = NULL;
    mem_u32 got = 0;
    unsigned int e;
    unsigned int i;
    unsigned int first = 1;

    fp = fopen(path, "wb");
    if (!fp) {
        fprintf(stderr, "cannot write dump: %s\n", path);
        return;
    }
    if (nexp && rec) {
        ex = (mem_fx *)calloc((size_t)rec * nexp, sizeof(mem_fx));
        if (ex)
            got = act_export(ex, rec * nexp);
    }
    fprintf(fp, "{\"dim\":%u,\"nout\":%u,\"nexp\":%u,\"steps\":%u,\n",
            dim, nout, nexp, g_steps_done);
    fprintf(fp, "\"samples\":[");
    for (i = 0; i < g_samp_n; i++) {
        unsigned int j;

        fprintf(fp, "%s{\"s\":%u,\"e\":%ld,\"v\":[", first ? "" : ",",
                g_samp_step[i], g_samp_err[i]);
        first = 0;
        for (j = 0; j < dim; j++)
            fprintf(fp, "%s%ld", j ? "," : "", (long)g_samp[(size_t)i * dim + j]);
        fprintf(fp, "],\"d\":[");
        for (j = 0; j < dim; j++)
            fprintf(fp, "%s%ld", j ? "," : "", (long)g_samp_ev[(size_t)i * dim + j]);
        fprintf(fp, "]}");
    }
    fprintf(fp, "],\n\"experts\":[");
    for (e = 0; e < nexp && ex; e++) {
        unsigned int j;
        mem_fx *base = ex + (size_t)e * rec;
        mem_fx *proto = base + (size_t)nout * dim + nout;
        mem_fx *tail = base + rec;

        if ((size_t)(e + 1u) * rec > got)
            break;
        fprintf(fp, "%s{\"p\":[", e ? "," : "");
        for (j = 0; j < dim; j++)
            fprintf(fp, "%s%ld", j ? "," : "", (long)proto[j]);
        fprintf(fp, "],\"cnt\":%ld,\"touch\":%ld,\"bad\":%ld,\"q\":%ld}",
                (long)tail[-4], (long)tail[-3], (long)tail[-2], (long)tail[-1]);
    }
    fprintf(fp, "]}\n");
    fclose(fp);
    free(ex);
    fprintf(stderr, "dumped: %s (%u samples, %u experts)\n", path, g_samp_n, nexp);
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
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc)
            g_dump = argv[++i];
        else if (!strcmp(argv[i], "--byte"))
            g_byte_mode = 1;
        else if (!strcmp(argv[i], "--onehot") && i + 1 < argc)
            g_onehot = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--cls"))
            g_cls = 1;
        else if (!strcmp(argv[i], "--seedcar") && i + 1 < argc)
            g_seedcar = argv[++i];
        else if (!strcmp(argv[i], "--gen") && i + 1 < argc)
            g_gen = (unsigned int)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--probe"))
            g_probe = 1;
    }
    if (!path) {
        fprintf(stderr, "usage: fit_real --data <path> [--model <file>] "
                        "[--dim N] [--steps N] [--batch N] [--units N] "
                        "[--width N] [--dump <json>] [--byte]\n");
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
    if (g_onehot)
        dim = g_onehot * 256u;
    if (!act_set_in(dim)) {
        fprintf(stderr, "cannot set dim %u\n", dim);
        return 1;
    }
    /* 逐字节模式一次只猜一个字节；分类模式输出 256 路分数。 */
    width = g_byte_mode ? (g_cls ? 256u : 1u) : (g_width ? g_width : dim);
    if (width != act_width() && !act_set_width(width)) {
        fprintf(stderr, "cannot set width %u\n", width);
        return 1;
    }    if (!loaded) {
        act_set_units(g_units);
        act_set_ugrow(g_units == 0u);
    }
    act_set_batch(g_batch);
    if (g_cls)
        act_set_cls(1u);
    if (g_seedcar)
        seed_car(g_seedcar);

    dim = act_nin_of();
    g_prev = (mem_fx *)calloc(dim, sizeof(mem_fx));
    g_cur = (mem_fx *)calloc(dim, sizeof(mem_fx));
    g_tx = (mem_fx *)calloc((size_t)16u * dim, sizeof(mem_fx));
    g_ty = (mem_fx *)calloc((size_t)16u * act_width(), sizeof(mem_fx));
    if (g_byte_mode)
        g_ring = (mem_fx *)calloc(g_onehot ? g_onehot : dim, sizeof(mem_fx));
    if (g_dump)
        g_samp = (mem_fx *)calloc((size_t)DUMP_MAX * dim, sizeof(mem_fx));
    if (g_dump)
        g_samp_ev = (mem_fx *)calloc((size_t)DUMP_MAX * dim, sizeof(mem_fx));
    if (!g_prev || !g_cur || !g_tx || !g_ty || (g_dump && (!g_samp || !g_samp_ev))) {
        fprintf(stderr, "out of memory for dim %u\n", dim);
        return 1;
    }
    if (!g_gen) {
        printf("step,train,test,units\n");
        fflush(stdout);
    }
    while (g_steps_done < g_max_steps && fgets(line, sizeof line, fp))
        feed_line(line, on_byte);
    fclose(fp);
    if (!save_model(g_model))
        fprintf(stderr, "cannot write model: %s\n", g_model);
    else
        fprintf(stderr, "saved: %s (total %u steps)\n", g_model, act_steps());
    if (g_dump)
        dump_model(g_dump);
    if (g_probe)
        probe();
    if (g_gen)
        gen_text(g_gen);
    return 0;
}
