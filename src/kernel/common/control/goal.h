#ifndef AEVUM_COMMON_CONTROL_GOAL_H
#define AEVUM_COMMON_CONTROL_GOAL_H

#include "geom_types.h"

/*
 * Goal is the external control surface.  It describes where the body should
 * end up, never how the actuators should move.  The wire format is a small
 * TLV container so new goal parameters do not change the frame header.
 *
 *   G | version | flags | kind | goal_id u32 | ttl_ms u16 | count u8 | rsvd
 *   then count * (type u8 | len u8 | value len bytes, little endian)
 *
 * Unknown parameter types are preserved by the decoder.  The motion layer
 * decides which parameters a goal kind requires; unknown goal kinds are
 * rejected there, not by this codec.
 */
#define GOAL_MAGIC 0x47u
#define GOAL_VERSION 1u
#define GOAL_MAX_PARAMS 8u
#define GOAL_MAX_WIRE 64u

#define GOAL_FLAG_NONE   0x00u
#define GOAL_FLAG_APPEND 0x01u

#define GOAL_KIND_MOVE  1u
#define GOAL_KIND_TURN  2u
#define GOAL_KIND_ORBIT 3u
#define GOAL_KIND_DRIVE 4u
#define GOAL_KIND_STOP  5u
#define GOAL_KIND_HOLD  6u
#define GOAL_KIND_GOTO  7u

#define GOAL_PARAM_DISTANCE 1u
#define GOAL_PARAM_ANGLE    2u
#define GOAL_PARAM_X        3u
#define GOAL_PARAM_Z        4u
#define GOAL_PARAM_YAW      5u
#define GOAL_PARAM_RADIUS   6u

#define GOAL_STATE_IDLE       0u
#define GOAL_STATE_ACCEPTED   1u
#define GOAL_STATE_RUN        2u
#define GOAL_STATE_DONE       3u
#define GOAL_STATE_SUPERSEDED 4u
#define GOAL_STATE_REJECTED   5u
#define GOAL_STATE_HOLD       6u

#define GOAL_FAULT_NONE        0u
#define GOAL_FAULT_BAD_FRAME   1u
#define GOAL_FAULT_UNSUPPORTED 2u
#define GOAL_FAULT_BAD_PARAM   3u
#define GOAL_FAULT_STALE       4u
#define GOAL_FAULT_GEOM        5u
#define GOAL_FAULT_TIMEOUT     6u

struct goal_param {
    unsigned char type;
    unsigned char len;
    geom_i32 value;
};

struct goal {
    geom_u32 id;
    unsigned short ttl_ms;
    unsigned char kind;
    unsigned char flags;
    unsigned char count;
    struct goal_param params[GOAL_MAX_PARAMS];
};

struct goal_status {
    geom_u32 id;
    unsigned char state;
    unsigned char kind;
    unsigned char fault;
    unsigned char reserved;
    geom_u32 tick;
};

int goal_decode(const unsigned char *buf, geom_u32 len, struct goal *out);
int goal_encode(const struct goal *goal, unsigned char *buf, geom_u32 cap,
                geom_u32 *out_len);
geom_i32 goal_param_i32(const struct goal *goal, unsigned char type,
                        geom_i32 fallback);
int goal_status_decode(const unsigned char *buf, geom_u32 len,
                       struct goal_status *out);
int goal_status_encode(const struct goal_status *status, unsigned char *buf,
                       geom_u32 cap, geom_u32 *out_len);

#endif
