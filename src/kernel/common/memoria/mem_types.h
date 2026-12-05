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

typedef mem_i32 mem_fx;

#define MEM_FX_BITS 16
#define MEM_FX_ONE 65536
#define MEM_FX_MAX 0x7FFFFFFF
#define MEM_FX_MIN (-0x7FFFFFFF)

_Static_assert(sizeof(mem_i32) == 4u, "mem_i32 must be 32-bit");
_Static_assert(sizeof(mem_i64) == 8u, "mem_i64 must be 64-bit");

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
