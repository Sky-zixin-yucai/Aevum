#include "project_math.h"

#include <stddef.h>

static mem_u32 udiv64_32(mem_u64 n, mem_u32 d)
{
    mem_u64 q = 0;
    mem_u64 rem = 0;
    int i;

    if (d == 0)
        return 0xFFFFFFFFu;
    for (i = 63; i >= 0; i--) {
        rem = (rem << 1) | ((n >> i) & 1u);
        if (rem >= (mem_u64)d) {
            rem -= (mem_u64)d;
            q |= (mem_u64)1 << i;
        }
    }
    return (mem_u32)q;
}

mem_i64 mem_div64(mem_i64 a, mem_u32 b)
{
    int neg = 0;
    mem_u64 n;
    mem_u32 q;

    if (a < 0) {
        neg = 1;
        n = (mem_u64)(-a);
    } else {
        n = (mem_u64)a;
    }
    q = udiv64_32(n, b);
    return neg ? -(mem_i64)q : (mem_i64)q;
}

mem_fx mem_div(mem_fx a, mem_fx b)
{
    int neg = 0;
    mem_u64 n;
    mem_u32 d;
    mem_u32 q;

    if (b == 0)
        return a >= 0 ? MEM_FX_MAX : MEM_FX_MIN;

    if (a < 0) {
        neg = !neg;
        n = (mem_u64)(-(mem_i64)a);
    } else {
        n = (mem_u64)a;
    }
    if (b < 0) {
        neg = !neg;
        d = (mem_u32)(-(mem_i64)b);
    } else {
        d = (mem_u32)b;
    }

    q = udiv64_32(n << MEM_FX_BITS, d);
    if (q > (mem_u32)MEM_FX_MAX)
        return neg ? MEM_FX_MIN : MEM_FX_MAX;
    return neg ? -(mem_fx)q : (mem_fx)q;
}

static mem_u64 isqrt64(mem_u64 n)
{
    mem_u64 res = 0;
    mem_u64 bit = (mem_u64)1 << 62;

    while (bit > n)
        bit >>= 2;
    while (bit != 0) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

mem_fx mem_sqrt(mem_fx x)
{
    if (x <= 0)
        return 0;
    return (mem_fx)isqrt64((mem_u64)x << MEM_FX_BITS);
}

mem_fx mem_exp(mem_fx x)
{
    /* 2^f Taylor coefficients, f in [0,1). */
    static const mem_fx c5 = 87;     /* 0.001333 */
    static const mem_fx c4 = 630;    /* 0.009618 */
    static const mem_fx c3 = 3638;   /* 0.055504 */
    static const mem_fx c2 = 15744;  /* 0.240227 */
    static const mem_fx c1 = 45426;  /* 0.693147 */
    mem_fx y;
    mem_fx f;
    mem_fx p;
    mem_i32 k;
    mem_i64 out;

    if (x > mem_from_int(15))
        return MEM_FX_MAX;
    if (x < mem_from_int(-15))
        return 0;

    /* log2(e) = 1.4426950408889634 -> 94548 in Q16.16. */
    y = mem_mul(x, 94548);
    k = y >> MEM_FX_BITS;
    f = y - (k << MEM_FX_BITS);

    p = c5;
    p = mem_add(mem_mul(p, f), c4);
    p = mem_add(mem_mul(p, f), c3);
    p = mem_add(mem_mul(p, f), c2);
    p = mem_add(mem_mul(p, f), c1);
    p = mem_add(mem_mul(p, f), MEM_FX_ONE);

    if (k >= 0) {
        if (k > 20)
            return MEM_FX_MAX;
        out = ((mem_i64)p) << k;
    } else {
        out = ((mem_i64)p) >> (-k);
    }
    return (mem_fx)mem_sat(out);
}

mem_fx mem_sigmoid(mem_fx x)
{
    if (x >= mem_from_int(12))
        return MEM_FX_ONE;
    if (x <= mem_from_int(-12))
        return 0;
    return mem_div(MEM_FX_ONE, mem_add(MEM_FX_ONE, mem_exp(-x)));
}

mem_fx mem_tanh(mem_fx x)
{
    mem_fx ax = mem_abs(x);
    mem_fx t;

    if (ax >= mem_from_int(8))
        return x >= 0 ? MEM_FX_ONE : -MEM_FX_ONE;

    /* Near zero the sigmoid form loses precision to cancellation, so use the
     * cubic Taylor branch below |x| = 0.5. */
    if (ax < MEM_FX_ONE / 2) {
        mem_fx x2 = mem_mul(x, x);
        mem_fx term = mem_mul(x, x2);
        mem_fx t3 = mem_div(term, mem_from_int(3));
        mem_fx t5 = mem_mul(mem_mul(term, x2), 8738); /* 2/15 */
        return mem_sub(mem_add(x, t5), t3);
    }

    t = mem_div(MEM_FX_ONE, mem_add(MEM_FX_ONE, mem_exp(-mem_add(x, x))));
    return mem_sub(mem_mul(t, mem_from_int(2)), MEM_FX_ONE);
}

mem_fx mem_gelu(mem_fx x)
{
    /* tanh approximation of GELU; sqrt(2/pi) = 0.7978845608. */
    static const mem_fx k = 52300;
    mem_fx x3 = mem_mul(mem_mul(x, x), x);
    mem_fx inner = mem_add(x, mem_mul(x3, 2932)); /* 0.044715 */

    inner = mem_mul(k, inner);
    inner = mem_tanh(inner);
    inner = mem_add(MEM_FX_ONE, inner);
    return mem_div(mem_mul(x, inner), mem_from_int(2));
}

mem_fx mem_relu(mem_fx x)
{
    return x > 0 ? x : 0;
}

mem_fx mem_clamp(mem_fx x, mem_fx lo, mem_fx hi)
{
    if (x < lo)
        return lo;
    if (x > hi)
        return hi;
    return x;
}

mem_fx mem_norm(const mem_fx *v, unsigned int n)
{
    mem_i64 sum = 0;
    unsigned int i;

    for (i = 0; i < n; i++)
        sum += ((mem_i64)v[i] * (mem_i64)v[i]) >> MEM_FX_BITS;
    return mem_sqrt((mem_fx)mem_sat(sum));
}

void mem_rms_norm(mem_fx *v, unsigned int n, mem_fx eps)
{
    mem_i64 sum = 0;
    mem_fx rms;
    unsigned int i;

    if (n == 0)
        return;
    for (i = 0; i < n; i++)
        sum += ((mem_i64)v[i] * (mem_i64)v[i]) >> MEM_FX_BITS;
    sum = mem_div64(sum, n);
    rms = mem_add(mem_sqrt((mem_fx)mem_sat(sum)), eps);
    if (rms <= 0)
        return;
    for (i = 0; i < n; i++)
        v[i] = mem_div(v[i], rms);
}

/*
 * 矩阵 × 向量的一份实现。n_out 行，每行 n_in 个权重，外加各自的偏置。
 * 逐项先按 shift 右移再累加，与 ring.c 原来的 mat_vec 逐位相同；
 * 语言核的 Q20 只要把 shift 传 20 就是从前的算法。
 */
void mem_linear(mem_fx *out, const mem_fx *w, const mem_fx *b,
                const mem_fx *x, mem_u32 n_out, mem_u32 n_in, mem_u32 shift)
{
    mem_u32 o;
    mem_u32 i;

    for (o = 0; o < n_out; o++) {
        const mem_fx *row = w + (size_t)o * n_in;
        mem_i64 acc = (b != 0) ? (mem_i64)b[o] : 0;

        for (i = 0; i < n_in; i++)
            acc += ((mem_i64)row[i] * (mem_i64)x[i]) >> shift;
        out[o] = (mem_fx)mem_sat(acc);
    }
}

/*
 * 一个位置落一格：查表（可选逐位置固定置换），叠上位置向量，写进自己的槽。
 * 全项目只有这一处做"id → 向量"：语言核的窗口摊开、语义入口的词那一支，
 * 都从这里过。
 */
static void emb_slot(mem_fx *dst, const mem_fx *tab, mem_u32 tabw,
                     unsigned short id, const unsigned int *perm,
                     const mem_fx *pos, mem_u32 width)
{
    const mem_fx *row = tab + (size_t)id * tabw;
    mem_u32 k;

    for (k = 0; k < width; k++) {
        mem_fx e = row[perm != 0 ? perm[k] : k];

        if (pos != 0)
            e = (mem_fx)((mem_i64)e + (mem_i64)pos[k]);
        dst[k] = e;
    }
}

/*
 * 每位置落格：dst[t*width ..] 各自一格，不求和。语言核的窗口摊开走这条。
 */
void mem_emb_place(mem_fx *dst, mem_u32 width, const mem_fx *tab, mem_u32 tabw,
                   const unsigned short *ids, mem_u32 nids,
                   const unsigned int *perm, const mem_fx *pos)
{
    mem_u32 t;

    for (t = 0; t < nids; t++)
        emb_slot(dst + (size_t)t * width, tab, tabw, ids[t],
                 perm != 0 ? perm + (size_t)t * width : 0,
                 pos != 0 ? pos + (size_t)t * width : 0, width);
}

/*
 * 1 号 语义入口 —— 全项目唯一的一份嵌入实现。
 *
 * 两种源进来，一个口子出去，两路各自投影再相加（不并塞：并塞会把词淹掉，
 * 见 lab\emb 的实验），最后 tanh 一次：
 *
 *   h[o] = tanh( bc[o] + Σ_c wc[o][c] * cont[c]
 *              + Σ_v wv[o][v] * vec[v] )
 *   vec[v] = Σ_l ( tab[ids[l]*tabw + perm[l*nv+v]] + pos[l*nv+v] )
 *
 * perm 是每个位置的固定通道置换，不加参数也不加乘加，只换查表下标：
 * 交换窗口两端的词，和式就不再相等，顺序才真的进去（同上实验）。
 *
 * 词那一路不接时，wv/tab/ids/perm/pos 全部传空，这段就只剩世界那一路，
 * 与改之前逐位相同。
 */
#define MEM_EMB_MAX 64

void mem_emb_run(mem_fx *h, mem_u32 dim,
                 const mem_fx *wc, const mem_fx *bc, const mem_fx *cont, mem_u32 nc,
                 const mem_fx *wv, const mem_fx *bv, mem_u32 nv,
                 const mem_fx *tab, mem_u32 tabw, const unsigned short *ids,
                 mem_u32 nids, const unsigned int *perm, const mem_fx *pos,
                 mem_u32 shift)
{
    mem_fx t[MEM_EMB_MAX];
    mem_fx u[MEM_EMB_MAX];
    mem_fx vec[MEM_EMB_MAX];
    mem_u32 o;
    mem_u32 l;
    mem_u32 v;

    if (dim > MEM_EMB_MAX || nv > MEM_EMB_MAX)
        return;

    if (wc != 0 && cont != 0 && nc > 0) {
        mem_linear(t, wc, bc, cont, dim, nc, shift);
    } else {
        for (o = 0; o < dim; o++)
            t[o] = (bc != 0) ? bc[o] : 0;
    }

    if (wv != 0 && tab != 0 && ids != 0 && nids > 0 && nv > 0) {
        mem_fx row[MEM_EMB_MAX];

        for (v = 0; v < nv; v++)
            vec[v] = 0;
        for (l = 0; l < nids; l++) {
            emb_slot(row, tab, tabw, ids[l],
                     perm != 0 ? perm + (size_t)l * nv : 0,
                     pos != 0 ? pos + (size_t)l * nv : 0, nv);
            for (v = 0; v < nv; v++)
                vec[v] = mem_add(vec[v], row[v]);
        }
        mem_linear(u, wv, bv, vec, dim, nv, shift);
        for (o = 0; o < dim; o++)
            t[o] = mem_add(t[o], u[o]);
    }

    for (o = 0; o < dim; o++)
        h[o] = mem_tanh(t[o]);
}

/*
 * 2 号 网络层：LAG 接法，卷积与三值网络之间的唯一一段。
 *
 * 卷积给出的是"未压平"的子核响应（每个子核一个数，各自带自己的滞后）。
 * 这里按滞后把它们分成三份：Q 读滞后 0/1，K 读 2/3，V 读 4/5；三份不再并列，
 * 而是按 V→K→Q 依次接——K 那一路的输入里叠着 V 的结果，Q 那一路叠着 K 的。
 * 顺序、切片、饱和后的量都保持原样，不在这里做任何池化。
 *
 * 实测：同样的子核，这样接比三份并列高 1.6 个点，且对权重漂移最稳。
 */
void mem_net_lag(mem_fx *q, mem_fx *k, mem_fx *v,
                 const mem_fx *sub,
                 const unsigned int *sq, const unsigned int *sk,
                 const unsigned int *sv, mem_u32 ns,
                 const mem_fx *wq, const mem_fx *wk, const mem_fx *wv,
                 const mem_fx *mk, const mem_fx *mq, mem_u32 dim)
{
    mem_fx prev[16];   /* 与 MEM_DIM 同宽；这一层不放宽，调用方传 dim ≤ 16 */
    unsigned int j, u;
    mem_i64 acc;

    if (dim > 16)
        return;        /* 宽度不够就不算，宁可空手也不越界 */

    /* 第一段：V（只看自己那份滞后，没有上一段） */
    for (j = 0; j < dim; j++) {
        acc = 0;
        for (u = 0; u < ns; u++)
            acc += mem_mul64(wv[j * ns + u], sub[sv[u]]);
        v[j] = mem_tanh((mem_fx)mem_sat(acc));
        prev[j] = v[j];
    }
    /* 第二段：K（自己的滞后 + 上一段的 V） */
    for (j = 0; j < dim; j++) {
        acc = 0;
        for (u = 0; u < ns; u++)
            acc += mem_mul64(wk[j * ns + u], sub[sk[u]]);
        for (u = 0; u < dim; u++)
            acc += mem_mul64(mk[j * dim + u], prev[u]);
        k[j] = mem_tanh((mem_fx)mem_sat(acc));
        prev[j] = k[j];
    }
    /* 第三段：Q（自己的滞后 + 上一段的 K） */
    for (j = 0; j < dim; j++) {
        acc = 0;
        for (u = 0; u < ns; u++)
            acc += mem_mul64(wq[j * ns + u], sub[sq[u]]);
        for (u = 0; u < dim; u++)
            acc += mem_mul64(mq[j * dim + u], prev[u]);
        q[j] = mem_tanh((mem_fx)mem_sat(acc));
    }
}