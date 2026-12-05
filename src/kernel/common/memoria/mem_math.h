#ifndef AEVUM_COMMON_MEMORIA_MEM_MATH_H
#define AEVUM_COMMON_MEMORIA_MEM_MATH_H

#include "mem_types.h"

/*
 * Fixed point primitives for the cognitive layer.
 *
 * These are deliberately exact-by-construction rather than table driven:
 * a 2^k expansion gives an accurate exp, and sigmoid/tanh are derived from
 * it.  That keeps the module small in flash, gives the same result on host
 * and target, and leaves no table to regenerate when the dimensions change.
 */
mem_fx mem_div(mem_fx a, mem_fx b);

/*
 * 64/32 division.  rv32im has no 64-bit divide, and the freestanding kernel
 * does not link compiler-rt, so the core brings its own restoring divider
 * instead of emitting __divdi3/__udivdi3 calls.
 */
mem_i64 mem_div64(mem_i64 a, mem_u32 b);
mem_fx mem_sqrt(mem_fx x);
mem_fx mem_exp(mem_fx x);
mem_fx mem_sigmoid(mem_fx x);
mem_fx mem_tanh(mem_fx x);
mem_fx mem_gelu(mem_fx x);
mem_fx mem_relu(mem_fx x);
mem_fx mem_clamp(mem_fx x, mem_fx lo, mem_fx hi);

/* L2 norm of a vector, used for branch share and cosine similarity. */
mem_fx mem_norm(const mem_fx *v, unsigned int n);

/* x / (rms(x) + eps), in place.  eps is in Q16.16 as well. */
void mem_rms_norm(mem_fx *v, unsigned int n, mem_fx eps);

#endif
