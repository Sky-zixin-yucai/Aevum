#ifndef AEVUM_COMMON_CONTROL_INTENT_H
#define AEVUM_COMMON_CONTROL_INTENT_H

#include "geom_types.h"

/*
 * Intent is the one external control protocol.  A controller sends an
 * operation plus typed arguments; the kernel owns execution and hardware
 * access.  The frame is deliberately shape-agnostic: a body is declared with
 * an explicit joint table, never inferred from a model.
 *
 *   I | version | op | flags | intent_id u32 | ttl_ms u16 | argc u8 | rsvd
 *   argc * (type u8 | len u16 LE | value len bytes)
 *
 * Arguments may be scalars or packed blobs.  The decoder points into the
 * caller's buffer, so an intent is valid only while that buffer is alive.
 */
#define INTENT_MAGIC 0x49u
#define INTENT_VERSION 1u
#define INTENT_MAX_ARGS 8u
#define INTENT_ARG_MAX 256u
#define INTENT_MAX_WIRE 512u

#define INTENT_OP_NONE  0u
#define INTENT_OP_BIND  1u
#define INTENT_OP_JOINT 2u
#define INTENT_OP_MOVE  3u
#define INTENT_OP_TURN  4u
#define INTENT_OP_STOP  5u
#define INTENT_OP_HOLD  6u
#define INTENT_OP_PING  7u

#define INTENT_ARG_JOINTS   1u
#define INTENT_ARG_TARGETS  2u
#define INTENT_ARG_DISTANCE 3u
#define INTENT_ARG_ANGLE    4u

#define INTENT_RESULT_ACCEPTED    1u
#define INTENT_RESULT_REJECTED    2u
#define INTENT_RESULT_STALE       3u
#define INTENT_RESULT_UNSUPPORTED 4u
#define INTENT_RESULT_BAD_FRAME   5u

struct intent_arg {
    unsigned char type;
    unsigned short len;
    const unsigned char *data;
};

struct intent {
    unsigned char op;
    unsigned char flags;
    geom_u32 id;
    unsigned short ttl_ms;
    unsigned char argc;
    struct intent_arg args[INTENT_MAX_ARGS];
};

int intent_decode(const unsigned char *buf, geom_u32 len, struct intent *out);
int intent_encode(const struct intent *intent, unsigned char *buf,
                  geom_u32 cap, geom_u32 *out_len);
const struct intent_arg *intent_find(const struct intent *intent,
                                     unsigned char type);
geom_i32 intent_arg_i32(const struct intent_arg *arg, geom_i32 fallback);

#endif
