#ifndef FORTUNA_TINY_TYPES_H
#define FORTUNA_TINY_TYPES_H

/*
 * Freestanding fixed-width types.
 *
 * Keep the kernel away from libc headers.  The typedef names are the ones the
 * rest of Fortuna already uses, so a future Tiny/App shared layer does not have
 * to translate basic types.
 */

typedef signed char int8_t;
typedef unsigned char uint8_t;
typedef signed short int16_t;
typedef unsigned short uint16_t;
typedef signed int int32_t;
typedef unsigned int uint32_t;
typedef signed long long int64_t;
typedef unsigned long long uint64_t;

typedef __SIZE_TYPE__ size_t;
typedef __UINTPTR_TYPE__ uintptr_t;

/* 共享层（common 目录）只使用 u8/u32 这类短别名。 */
typedef uint8_t u8;
typedef uint32_t u32;
typedef int32_t s32;

/* 32-bit target now; these are the seams for a future RV64/Sv39 port. */
typedef uint32_t vaddr_t;
typedef uint32_t paddr_t;
typedef int32_t sysarg_t;
typedef int32_t ssize_t;

typedef _Bool bool;
#define true 1
#define false 0

#ifndef NULL
#define NULL ((void *)0)
#endif

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#endif
