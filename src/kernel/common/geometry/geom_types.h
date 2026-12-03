#ifndef AEVUM_COMMON_GEOM_TYPES_H
#define AEVUM_COMMON_GEOM_TYPES_H

/*
 * Geometry is a freestanding kernel module.  Do not include libc headers here.
 * The names deliberately do not collide with the per-kernel u32/i32 typedefs;
 * a caller can pass an int32_t where geom_i32 is expected because both are
 * the same underlying type.
 */
typedef signed int geom_i32;
typedef unsigned int geom_u32;
typedef signed long long geom_i64;
typedef unsigned long long geom_u64;

_Static_assert(sizeof(geom_i32) == 4u, "geom_i32 must be 32-bit");
_Static_assert(sizeof(geom_i64) == 8u, "geom_i64 must be 64-bit");

#endif
