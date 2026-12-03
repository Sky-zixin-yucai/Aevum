#ifndef AEVUM_COMMON_GEOM_FIXED_H
#define AEVUM_COMMON_GEOM_FIXED_H

#include "geom_types.h"

/*
 * Q16.16 fixed point.  The ESP32-C3 has no hardware FPU, so every geometry
 * value and every trigonometric table entry stays fixed point.  That also
 * makes the same code valid on the RV32 App kernel and the x86 reference
 * kernel without a soft-float ABI dependency.
 */
#define FXBITS 16
#define FXONE  65536

static inline geom_i32 fx_mul(geom_i32 a, geom_i32 b)
{
    return (geom_i32)(((geom_i64)a * (geom_i64)b) >> FXBITS);
}

geom_i32 fx_div(geom_i32 a, geom_i32 b);
geom_i64 geom_div64(geom_i64 a, geom_i64 b);
geom_u32 isqrt64(geom_u64 n);
geom_i32 fx_sqrt(geom_i32 x);

#endif
