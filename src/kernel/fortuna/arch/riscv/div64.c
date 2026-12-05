/*
 * RV32 没有 64 位除法指令，clang 会把 int64 / uint64 的除法降成对
 * __udivdi3 / __divdi3 / __umoddi3 / __moddi3 的调用。内核是 -nostdlib，
 * 这几个符号没人提供，链接时会缺席。
 *
 * 做法与 Linux lib/math/div64.c 同一条路：移位减法，32 轮，不需要库。
 * 只在行为核的定点换算里用到，10 Hz 一拍，代价可以不看。
 */

unsigned long long __udivdi3(unsigned long long n, unsigned long long d)
{
    unsigned long long q = 0;
    unsigned long long r = 0;
    int i;

    if (d == 0ull)
        return 0ull;

    for (i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1ull);
        if (r >= d) {
            r -= d;
            q |= 1ull << i;
        }
    }
    return q;
}

unsigned long long __umoddi3(unsigned long long n, unsigned long long d)
{
    unsigned long long r = 0;
    int i;

    if (d == 0ull)
        return 0ull;

    for (i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1ull);
        if (r >= d)
            r -= d;
    }
    return r;
}

long long __divdi3(long long n, long long d)
{
    unsigned long long un;
    unsigned long long ud;
    unsigned long long q;
    int neg = 0;

    if (n < 0) {
        un = (unsigned long long)(-(n + 1)) + 1ull;
        neg = !neg;
    } else {
        un = (unsigned long long)n;
    }
    if (d < 0) {
        ud = (unsigned long long)(-(d + 1)) + 1ull;
        neg = !neg;
    } else {
        ud = (unsigned long long)d;
    }

    q = __udivdi3(un, ud);
    return neg ? -(long long)q : (long long)q;
}

long long __moddi3(long long n, long long d)
{
    unsigned long long un;
    unsigned long long ud;
    unsigned long long r;

    un = n < 0 ? (unsigned long long)(-(n + 1)) + 1ull : (unsigned long long)n;
    ud = d < 0 ? (unsigned long long)(-(d + 1)) + 1ull : (unsigned long long)d;

    r = __umoddi3(un, ud);
    return n < 0 ? -(long long)r : (long long)r;
}
