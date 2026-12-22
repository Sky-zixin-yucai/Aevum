/*
 * S31 上的最小内存原语。
 *
 * 为什么要自己写：板上是 -ffreestanding -nostdlib，编译器照样会把结构体
 * 赋值、数组清零编译成 memcpy/memset 调用（行为核的 mem_grow_unit 与
 * mem_step 里就各有一处），前几次链接没暴露只是因为当时没有谁按值传
 * 结构体。共享的 common/libc/libc.c 有两千多行、拖着 strtoll/printf 那
 * 一串，为了四个函数把整份 libc 拉进 512 KB 的 SRAM 不值当。
 *
 * 只放内核真的会调到的那几个；按字节走，不假设对齐——权重体是 uint32
 * 数组但段头是字节流，混着拷。
 */
#include <stddef.h>

void *memcpy(void *dst, const void *src, size_t len)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;

    while (len--)
        *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t len)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;

    if (d == s || len == 0u)
        return dst;

    if (d < s || d >= s + len) {
        while (len--)
            *d++ = *s++;
        return dst;
    }

    d += len;
    s += len;
    while (len--)
        *--d = *--s;
    return dst;
}

void *memset(void *dst, int value, size_t len)
{
    unsigned char *d = (unsigned char *)dst;

    while (len--)
        *d++ = (unsigned char)value;
    return dst;
}

int memcmp(const void *lhs, const void *rhs, size_t len)
{
    const unsigned char *a = (const unsigned char *)lhs;
    const unsigned char *b = (const unsigned char *)rhs;

    while (len--) {
        if (*a != *b)
            return (int)*a - (int)*b;
        a++;
        b++;
    }
    return 0;
}
