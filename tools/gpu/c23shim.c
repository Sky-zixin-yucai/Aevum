/*
 * c23shim —— 把 glibc 2.38 的 C23 重定向挡在链接之外。
 *
 * 为什么要这一份：g++ 在 Linux 上默认定义 _GNU_SOURCE，glibc 2.38 起因此把
 * strtol/strtoul/strtoll/strtoull 宏重定向到 __isoc23_* 系列。kali 的 glibc 是
 * 2.43，编出来的二进制于是把符号版本吊在 GLIBC_2.38 上 —— 云端 Ubuntu 22.04 的
 * glibc 2.35 解析不到，直接 "version `GLIBC_2.38` not found"。
 *
 * 关掉 GNU 扩展会丢 pthread_cond_clockwait 之类的声明，全静态又会断在
 * dlopen("libcuda.so.1") 的 __libc_early_init 断言上（静态可执行文件不生成
 * .dynsym）。剩下的干净路子只有一条：动态链接，但把这几个符号自己实现，
 * 二进制就不再向 glibc 索要 2.38。
 *
 * 注意本文件故意不 include <stdlib.h>：那会把 strtol 宏展开成本文件要定义的
 * __isoc23_strtol，调用变成自己调自己。所以解析逻辑自带一份，语义按 C 标准
 * （跳过前导空白、可选正负号、base=0 时按 0x/0 前缀自动判 16/8、end 指到
 * 第一个没消费的字符）。
 */

#include <stdint.h>
#include <stdio.h>

typedef unsigned long aev_ulong;
typedef unsigned long long aev_ull;

static int aev_digit(int c, int base)
{
    int d = -1;

    if (c >= '0' && c <= '9')
        d = c - '0';
    else if (c >= 'a' && c <= 'z')
        d = c - 'a' + 10;
    else if (c >= 'A' && c <= 'Z')
        d = c - 'A' + 10;
    return (d < base) ? d : -1;
}

static aev_ull aev_parse(const char *s, char **end, int base, int *neg)
{
    const char *p = s;
    const char *start = s;
    aev_ull acc = 0;
    int any = 0;

    *neg = 0;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '\v' || *p == '\f')
        p++;
    if (*p == '-') {
        *neg = 1;
        p++;
    } else if (*p == '+') {
        p++;
    }
    if (base == 0 || base == 16) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            p += 2;
            base = 16;
        }
    }
    if (base == 0) {
        if (p[0] == '0')
            base = 8;
        else
            base = 10;
    }
    for (;;) {
        int d = aev_digit((unsigned char)*p, base);

        if (d < 0)
            break;
        acc = acc * (aev_ull)base + (aev_ull)d;
        any = 1;
        p++;
    }
    if (end)
        *end = (char *)(any ? p : start);
    return acc;
}

long __isoc23_strtol(const char *s, char **end, int base)
{
    int neg;
    aev_ull v = aev_parse(s, end, base, &neg);

    return neg ? -(long)v : (long)v;
}

unsigned long __isoc23_strtoul(const char *s, char **end, int base)
{
    int neg;
    aev_ull v = aev_parse(s, end, base, &neg);

    return (unsigned long)(neg ? (aev_ull)0 - v : v);
}

long long __isoc23_strtoll(const char *s, char **end, int base)
{
    int neg;
    aev_ull v = aev_parse(s, end, base, &neg);

    return neg ? -(long long)v : (long long)v;
}

unsigned long long __isoc23_strtoull(const char *s, char **end, int base)
{
    int neg;
    aev_ull v = aev_parse(s, end, base, &neg);

    return neg ? (aev_ull)0 - v : v;
}

/*
 * arc4random 是 glibc 2.36 才有的符号，而 libcudart_static.a 会引用它；
 * 不补这一份，二进制就还是会向 glibc 索要 GLIBC_2.36，云端 2.35 拒绝加载。
 * 这里直接从 /dev/urandom 取四个字节，够 cudart 那处用途。
 */
uint32_t arc4random(void)
{
    uint32_t v = 0;
    FILE *f = fopen("/dev/urandom", "rb");

    if (f) {
        if (fread(&v, 1, sizeof v, f) != sizeof v)
            v = 0;
        fclose(f);
    }
    return v;
}
