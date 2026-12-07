#include "att.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/*
 * 一窗之内的注意力。四张同尺寸方阵：问、键、值、输出。
 * 没有偏置——偏置在这里只相当于给每个位置加同一个常数，
 * 而位置关系已经由输入向量自己带着，加上去只会多一份要调的参数。
 */
#define BSHIFT 20
#define BONE ((mem_i64)1 << BSHIFT)
#define A_WCLAMP ((mem_i64)2 * BONE)
#define A_ACLAMP ((mem_i64)64 * BONE)

#define AW (ATT_DIM * ATT_DIM)
#define AX (ATT_CTX * ATT_DIM)

static mem_fx *awq;
static mem_fx *awk;
static mem_fx *awv;
static mem_fx *awo;
static mem_fx *ahead;   /* 这窗的输入，含位置 */
static mem_fx *aq;
static mem_fx *ak;
static mem_fx *av;
static mem_fx *ac;      /* 加权求和后的上下文向量 */
static mem_fx *ay;      /* 全窗每个位置的落点 */
static mem_fx *adx;     /* 回给输入的梯度 */
static mem_fx *ado;     /* 输出项的梯度，和残差分开记 */
static mem_fx *ady;     /* 累积的输出梯度，全窗 */
static double *aatt;    /* 注意力权重，行归一 */
static double *ada;     /* 权重的梯度，算完即用 */
static mem_i32 alr = 8192;
static unsigned int arnd = 0x9e3779b9u;

static int aclamp(mem_i64 v)
{
    if (v > A_WCLAMP)
        return (int)A_WCLAMP;
    if (v < -A_WCLAMP)
        return (int)-A_WCLAMP;
    return (int)v;
}

static int aclamp_act(mem_i64 v)
{
    if (v > A_ACLAMP)
        return (int)A_ACLAMP;
    if (v < -A_ACLAMP)
        return (int)-A_ACLAMP;
    return (int)v;
}

static int arand(void)
{
    arnd = arnd * 1664525u + 1013904223u;
    return (int)(arnd >> 16) - 32768;
}

/* 方阵乘一个向量：out = w · v，w 是 ATT_DIM × ATT_DIM。 */
static void amv(const mem_fx *w, const mem_fx *v, mem_fx *out)
{
    int i;
    int d;

    for (i = 0; i < ATT_DIM; i++) {
        mem_i64 s = 0;

        for (d = 0; d < ATT_DIM; d++)
            s += (mem_i64)w[i * ATT_DIM + d] * v[d];
        out[i] = (mem_fx)aclamp(s >> BSHIFT);
    }
}

void att_init(void)
{
    unsigned int i;

    if (awq)
        return;
    awq = (mem_fx *)calloc(AW, sizeof(mem_fx));
    awk = (mem_fx *)calloc(AW, sizeof(mem_fx));
    awv = (mem_fx *)calloc(AW, sizeof(mem_fx));
    awo = (mem_fx *)calloc(AW, sizeof(mem_fx));
    ahead = (mem_fx *)calloc(AX, sizeof(mem_fx));
    aq = (mem_fx *)calloc(AX, sizeof(mem_fx));
    ak = (mem_fx *)calloc(AX, sizeof(mem_fx));
    av = (mem_fx *)calloc(AX, sizeof(mem_fx));
    ac = (mem_fx *)calloc(AX, sizeof(mem_fx));
    ay = (mem_fx *)calloc(AX, sizeof(mem_fx));
    ady = (mem_fx *)calloc(AX, sizeof(mem_fx));
    adx = (mem_fx *)calloc(AX, sizeof(mem_fx));
    ado = (mem_fx *)calloc(AX, sizeof(mem_fx));
    aatt = (double *)calloc((size_t)ATT_CTX * ATT_CTX, sizeof(double));
    ada = (double *)calloc((size_t)ATT_CTX * ATT_CTX, sizeof(double));
    if (!awq || !awk || !awv || !awo || !ahead || !aq || !ak || !av || !ac ||
        !ay || !adx || !ado || !ady || !aatt || !ada)
        return;
    /*
     * 四张表都按小随机起步。这里不能像嵌入那样给 O(1)：四张表连乘，
     * 给大了第一步分数就顶到 ±60，softmax 变成独热，梯度直接消失。
     */
    for (i = 0; i < AW; i++) {
        awq[i] = arand() / 2;
        awk[i] = arand() / 2;
        awv[i] = arand() / 2;
        awo[i] = arand() / 2;
    }
}

void att_free(void)
{
    free(awq); free(awk); free(awv); free(awo);
    free(ahead); free(aq); free(ak); free(av); free(ac);
    free(ay); free(adx); free(ado); free(ady); free(aatt); free(ada);
    awq = NULL; awk = NULL; awv = NULL; awo = NULL;
    ahead = NULL; aq = NULL; ak = NULL; av = NULL; ac = NULL;
    ay = NULL; adx = NULL; ado = NULL; ady = NULL; aatt = NULL; ada = NULL;
}

void att_forward(const mem_fx *x)
{
    int i;
    int j;
    int d;
    double inv;

    if (!awq)
        att_init();
    memcpy(ahead, x, sizeof(mem_fx) * AX);
    for (i = 0; i < ATT_CTX; i++) {
        const mem_fx *xi = ahead + i * ATT_DIM;

        amv(awq, xi, aq + i * ATT_DIM);
        amv(awk, xi, ak + i * ATT_DIM);
        amv(awv, xi, av + i * ATT_DIM);
    }
    inv = 1.0 / sqrt((double)ATT_DIM);
    for (i = 0; i < ATT_CTX; i++) {
        double mx = -1e30;
        double sum = 0.0;

        for (j = 0; j < ATT_CTX; j++) {
            mem_i64 s = 0;

            for (d = 0; d < ATT_DIM; d++)
                s += (mem_i64)aq[i * ATT_DIM + d] * ak[j * ATT_DIM + d];
            /* 点积已经是 Q20 的值，直接当分数；除根号维度只是把方差压回 1。 */
            aatt[(size_t)i * ATT_CTX + j] = (double)(s >> BSHIFT) * inv;
            if (aatt[(size_t)i * ATT_CTX + j] > mx)
                mx = aatt[(size_t)i * ATT_CTX + j];
        }
        for (j = 0; j < ATT_CTX; j++) {
            double e = exp(aatt[(size_t)i * ATT_CTX + j] - mx);

            aatt[(size_t)i * ATT_CTX + j] = e;
            sum += e;
        }
        if (sum <= 0.0)
            sum = 1.0;
        for (j = 0; j < ATT_CTX; j++)
            aatt[(size_t)i * ATT_CTX + j] /= sum;
    }
    /*
     * 每个位置把全窗的值加权收拢，乘输出表，加上自己那份残差，
     * 再把末尾 ATT_TAIL 个位置的落点按顺序拼成输出。顺序必须留在里面：
     * 下一步要猜的字节只看最近几个字节的先后，平均值给不出这个信息。
     */
    for (i = 0; i < ATT_CTX; i++) {
        for (d = 0; d < ATT_DIM; d++) {
            double s = 0.0;

            for (j = 0; j < ATT_CTX; j++)
                s += aatt[(size_t)i * ATT_CTX + j] * (double)av[j * ATT_DIM + d];
            ac[i * ATT_DIM + d] = (mem_fx)aclamp_act((mem_i64)s);
        }
    }
    for (i = 0; i < ATT_CTX; i++) {
        mem_fx o[ATT_DIM];
        const mem_fx *ci = ac + i * ATT_DIM;
        amv(awo, ci, o);
        for (d = 0; d < ATT_DIM; d++) {
            mem_i64 y = (mem_i64)o[d] + ahead[i * ATT_DIM + d];

            ay[i * ATT_DIM + d] = (mem_fx)aclamp(y);
        }
    }
}

void att_dy_clear(void)
{
    if (!ady)
        att_init();
    if (ady)
        memset(ady, 0, sizeof(mem_fx) * AX);
}

/* 把某个位置作为"末位"时该有的那 8 位梯度加进缓冲。 */
void att_dy_add(int base, const mem_fx *dy8)
{
    int k;
    int d;

    if (!ady)
        att_init();
    if (!ady)
        return;
    for (k = 0; k < ATT_TAIL; k++) {
        int t = base - (ATT_TAIL - 1) + k;

        if (t < 0 || t >= ATT_CTX)
            continue;
        for (d = 0; d < ATT_DIM; d++)
            ady[t * ATT_DIM + d] += dy8[k * ATT_DIM + d];
    }
}

const mem_fx *att_pos(void)
{
    return ay;
}

const mem_fx *att_out(void)
{
    static mem_fx tail[ATT_OUT];

    memcpy(tail, ay + (ATT_CTX - ATT_TAIL) * ATT_DIM,
           sizeof(mem_fx) * ATT_OUT);
    return tail;
}

void att_backward(void)
{
    int i;
    int j;
    int d;
    double inv = 1.0 / sqrt((double)ATT_DIM);
    mem_i64 *dq;
    mem_i64 *dk;
    mem_i64 *dv;

    if (!awq)
        return;
    memset(adx, 0, sizeof(mem_fx) * AX);
    dq = (mem_i64 *)calloc(AX, sizeof(mem_i64));
    dk = (mem_i64 *)calloc(AX, sizeof(mem_i64));
    dv = (mem_i64 *)calloc(AX, sizeof(mem_i64));
    if (!dq || !dk || !dv) {
        free(dq); free(dk); free(dv);
        return;
    }
    /*
     * 输出只是末尾 ATT_TAIL 个位置的落点。梯度只落在那几个位置上，
     * 其余位置没有直接梯度（只能靠注意力权重间接拿到）。
     */
    for (i = 0; i < AX; i++) {
        ado[i] = ady[i];
        /* 残差是全额，梯度也全额往回走。 */
        adx[i] = ady[i];
    }
    /* 先按 do 更新输出表，再算 dc，顺序不能反。 */
    for (i = 0; i < ATT_CTX; i++) {
        const mem_fx *ci = ac + i * ATT_DIM;

        for (d = 0; d < ATT_DIM; d++) {
            mem_i64 g = (mem_i64)ado[i * ATT_DIM + d] * alr >> BSHIFT;
            int k;

            for (k = 0; k < ATT_DIM; k++) {
                mem_i64 u = ((mem_i64)ci[k] * g >> BSHIFT);
                mem_i64 v = (mem_i64)awo[d * ATT_DIM + k] + u;

                awo[d * ATT_DIM + k] = (mem_fx)aclamp(v);
            }
        }
    }
    /* dc_i = Woᵀ do_i，再摊到各位置的 v 与注意力权重上。 */
    for (i = 0; i < ATT_CTX; i++) {
        mem_i64 dc[ATT_DIM];
        double rowsum = 0.0;

        for (d = 0; d < ATT_DIM; d++) {
            mem_i64 s = 0;
            int k;

            for (k = 0; k < ATT_DIM; k++)
                s += (mem_i64)awo[k * ATT_DIM + d] * ado[i * ATT_DIM + k];
            dc[d] = s >> BSHIFT;
        }
        for (j = 0; j < ATT_CTX; j++) {
            mem_i64 s = 0;
            double da;

            for (d = 0; d < ATT_DIM; d++)
                s += dc[d] * av[j * ATT_DIM + d];
            da = (double)(s >> BSHIFT);
            ada[(size_t)i * ATT_CTX + j] = da;
            rowsum += aatt[(size_t)i * ATT_CTX + j] * da;
            for (d = 0; d < ATT_DIM; d++)
                dv[j * ATT_DIM + d] += (mem_i64)(aatt[(size_t)i * ATT_CTX + j] * (double)dc[d]);
        }
        /*
         * softmax 的反传：ds = a * (da - Σ a·da)。
         * 少了后面那一项，等于把所有位置的权重一起抬高，行和不再是一。
         */
        for (j = 0; j < ATT_CTX; j++) {
            double a = aatt[(size_t)i * ATT_CTX + j];
            double ds = a * (ada[(size_t)i * ATT_CTX + j] - rowsum);

            for (d = 0; d < ATT_DIM; d++) {
                dq[i * ATT_DIM + d] += (mem_i64)(ds * (double)ak[j * ATT_DIM + d] * inv);
                dk[j * ATT_DIM + d] += (mem_i64)(ds * (double)aq[i * ATT_DIM + d] * inv);
            }
        }
    }
    /* 三张表各自乘输入，梯度同时回灌到输入向量上。 */
    for (i = 0; i < ATT_CTX; i++) {
        const mem_fx *xi = ahead + i * ATT_DIM;

        for (d = 0; d < ATT_DIM; d++) {
            mem_i64 gq = (dq[i * ATT_DIM + d] * alr) >> BSHIFT;
            mem_i64 gk = (dk[i * ATT_DIM + d] * alr) >> BSHIFT;
            mem_i64 gv = (dv[i * ATT_DIM + d] * alr) >> BSHIFT;
            int k;

            for (k = 0; k < ATT_DIM; k++) {
                mem_i64 w;

                w = (mem_i64)awq[d * ATT_DIM + k] + (((mem_i64)xi[k] * gq) >> BSHIFT);
                awq[d * ATT_DIM + k] = (mem_fx)aclamp(w);
                w = (mem_i64)awk[d * ATT_DIM + k] + (((mem_i64)xi[k] * gk) >> BSHIFT);
                awk[d * ATT_DIM + k] = (mem_fx)aclamp(w);
                w = (mem_i64)awv[d * ATT_DIM + k] + (((mem_i64)xi[k] * gv) >> BSHIFT);
                awv[d * ATT_DIM + k] = (mem_fx)aclamp(w);
                adx[i * ATT_DIM + k] += (mem_fx)(((mem_i64)dq[i * ATT_DIM + d] *
                                                 awq[d * ATT_DIM + k]) >> BSHIFT);
                adx[i * ATT_DIM + k] += (mem_fx)(((mem_i64)dk[i * ATT_DIM + d] *
                                                 awk[d * ATT_DIM + k]) >> BSHIFT);
                adx[i * ATT_DIM + k] += (mem_fx)(((mem_i64)dv[i * ATT_DIM + d] *
                                                 awv[d * ATT_DIM + k]) >> BSHIFT);
            }
        }
    }
    free(dq); free(dk); free(dv);
}

const mem_fx *att_dx(void) { return adx; }

void att_set_lr(mem_fx lr)
{
    alr = lr > 0 ? lr : 0;
}

mem_u32 att_size(void)
{
    return (mem_u32)(4 + 4 * (mem_u32)(4 * AW));
}

mem_u32 att_get(void *out, mem_u32 cap)
{
    unsigned char *z = (unsigned char *)out;
    mem_u32 need = att_size();
    mem_u32 off = 4;
    const mem_u32 magic = 0x41545431u;   /* "ATT1" */

    if (!out || cap < need || !awq)
        return 0;
    memcpy(z, &magic, 4);
    memcpy(z + off, awq, sizeof(mem_fx) * AW); off += sizeof(mem_fx) * AW;
    memcpy(z + off, awk, sizeof(mem_fx) * AW); off += sizeof(mem_fx) * AW;
    memcpy(z + off, awv, sizeof(mem_fx) * AW); off += sizeof(mem_fx) * AW;
    memcpy(z + off, awo, sizeof(mem_fx) * AW); off += sizeof(mem_fx) * AW;
    return off;
}

int att_set(const void *in, mem_u32 n)
{
    const unsigned char *z = (const unsigned char *)in;
    mem_u32 off = 4;
    mem_u32 magic;

    if (!in || n < 8)
        return 0;
    memcpy(&magic, z, 4);
    if (magic != 0x41545431u)
        return 0;
    if (!awq)
        att_init();
    if (n < att_size())
        return 0;
    memcpy(awq, z + off, sizeof(mem_fx) * AW); off += sizeof(mem_fx) * AW;
    memcpy(awk, z + off, sizeof(mem_fx) * AW); off += sizeof(mem_fx) * AW;
    memcpy(awv, z + off, sizeof(mem_fx) * AW); off += sizeof(mem_fx) * AW;
    memcpy(awo, z + off, sizeof(mem_fx) * AW); off += sizeof(mem_fx) * AW;
    return 1;
}
