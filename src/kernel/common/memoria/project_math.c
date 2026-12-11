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