#ifndef AEVUM_COMMON_MEMORIA_MEM_TYPES_H
#define AEVUM_COMMON_MEMORIA_MEM_TYPES_H

/*
 * Memoria core: fixed point only.
 *
 * The kernel builds for rv32imac, which has no F unit and no FPU, so the
 * cognitive layer follows the same rule as common/geometry: Q16.16 integers,
 * int64 intermediates, no float anywhere.  The type names are local on
 * purpose so this module can be compiled by the host test, the user program
 * and the kernel without pulling in a kernel-specific header.
 */
typedef signed int mem_i32;
typedef unsigned int mem_u32;
typedef signed long long mem_i64;
typedef unsigned long long mem_u64;
typedef unsigned char mem_u8;
/* 子词 id 是 16 位（词表 50257），账是 16 位有符号：嘴那张表全用这两个。 */
typedef unsigned short mem_u16;
typedef signed short mem_s16;

typedef mem_i32 mem_fx;

#define MEM_FX_BITS 16
#define MEM_FX_ONE 65536
#define MEM_FX_MAX 0x7FFFFFFF
#define MEM_FX_MIN (-0x7FFFFFFF)

/*
 * 编译期断言：这两种定点类型必须是 32 位和 64 位，Q16.16 的整个算法都靠它。
 *
 * 这里不用 _Static_assert：那是 C11 才有的关键字，编辑器（VS/IntelliSense）
 * 按 C99 或 C++ 解析这个头时会说"应输入类型说明符"——不是代码坏了，是它不认识。
 * 用"负数长度的数组"这一手，C89 起所有编译器和 C++ 都认，报错也一样硬。
 */
typedef char mem_check_i32_size[(sizeof(mem_i32) == 4u) ? 1 : -1];
typedef char mem_check_i64_size[(sizeof(mem_i64) == 8u) ? 1 : -1];

static inline mem_fx mem_from_int(int v)
{
    return (mem_fx)(v * MEM_FX_ONE);
}

static inline mem_i64 mem_sat(mem_i64 v)
{
    if (v > MEM_FX_MAX)
        return MEM_FX_MAX;
    if (v < MEM_FX_MIN)
        return MEM_FX_MIN;
    return v;
}

static inline mem_fx mem_add(mem_fx a, mem_fx b)
{
    return (mem_fx)mem_sat((mem_i64)a + (mem_i64)b);
}

static inline mem_fx mem_sub(mem_fx a, mem_fx b)
{
    return (mem_fx)mem_sat((mem_i64)a - (mem_i64)b);
}

static inline mem_i64 mem_mul64(mem_fx a, mem_fx b)
{
    return ((mem_i64)a * (mem_i64)b) >> MEM_FX_BITS;
}

static inline mem_fx mem_mul(mem_fx a, mem_fx b)
{
    return (mem_fx)mem_sat(mem_mul64(a, b));
}

static inline mem_fx mem_abs(mem_fx a)
{
    return a < 0 ? (mem_fx)-a : a;
}

#endif
