#include "fixed.h"

/* (a/b) in Q16.16 = (a<<16)/b, using shift-subtract to avoid a 64-bit divide. */
geom_i32 fx_div(geom_i32 a, geom_i32 b)
{
    geom_u32 ua, ub, q = 0, r = 0;
    int i, neg = 0, ovf = 0;

    if (b == 0)
        return (a < 0) ? (geom_i32)0x80000000 : (geom_i32)0x7FFFFFFF;

    if ((a < 0) != (b < 0)) neg = 1;
    ua = (a < 0) ? (geom_u32)(-(geom_i64)a) : (geom_u32)a;
    ub = (b < 0) ? (geom_u32)(-(geom_i64)b) : (geom_u32)b;

    for (i = 46; i >= 0; i--) {
        geom_u32 bit = (i >= FXBITS) ? ((ua >> (i - FXBITS)) & 1u) : 0u;
        r = (r << 1) | bit;
        if (r >= ub) {
            r -= ub;
            if (i < 32) q |= (1u << i);
            else        ovf = 1;
        }
    }
    if (ovf) return neg ? (geom_i32)0x80000000 : (geom_i32)0x7FFFFFFF;
    return neg ? -(geom_i32)q : (geom_i32)q;
}

/*
 * Signed 64-bit division for line2_project.  A plain `dot / den` would make
 * clang emit __divdi3; App and Tiny link freestanding without compiler-rt.
 * Restoring division with constant one-bit shifts avoids both libcalls and
 * variable 64-bit shifts.
 */
geom_i64 geom_div64(geom_i64 a, geom_i64 b)
{
    geom_u64 ua, ub, q = 0, r = 0;
    int i, neg = 0;

    if (b == 0)
        return (a < 0) ? (geom_i64)0x8000000000000000LL
                       : (geom_i64)0x7FFFFFFFFFFFFFFFLL;

    if ((a < 0) != (b < 0)) neg = 1;
    ua = (a < 0) ? (geom_u64)(-(a + 1)) + 1u : (geom_u64)a;
    ub = (b < 0) ? (geom_u64)(-(b + 1)) + 1u : (geom_u64)b;

    for (i = 0; i < 64; i++) {
        r = (r << 1) | (ua >> 63);
        ua <<= 1;
        q <<= 1;
        if (r >= ub) {
            r -= ub;
            q |= 1u;
        }
    }
    return neg ? -(geom_i64)q : (geom_i64)q;
}

geom_u32 isqrt64(geom_u64 n)
{
    geom_u64 res = 0, bit = (geom_u64)1 << 62;

    while (bit > n) bit >>= 2;
    while (bit) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return (geom_u32)res;
}

geom_i32 fx_sqrt(geom_i32 x)
{
    if (x <= 0) return 0;
    return (geom_i32)isqrt64((geom_u64)(geom_u32)x << FXBITS);
}
