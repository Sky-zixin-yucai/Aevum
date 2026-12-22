#ifndef AEVUM_COMMON_CONTROL_JOINT_H
#define AEVUM_COMMON_CONTROL_JOINT_H

#include "geom_types.h"

/*
 * Minimal programmable body interface.
 *
 * The kernel never guesses how many joints a machine has.  The external
 * application declares a table: joint id, home/min/max, and two calibration
 * gains.  "MOVE distance" then becomes a direct joint-target delta through
 * those gains; "TURN angle" does the same on the turn gain.  This keeps the
 * geometry primitives independent of the machine's shape and lets the
 * application fine-tune the mapping without writing kernel code.
 */
#define JOINT_MAX 8u
#define JOINT_DESC_WIRE 24u

#define JOINT_AXIS_LINEAR 0u
#define JOINT_AXIS_ROTARY 1u

#define JOINT_FLAG_INVERT 0x01u

struct joint_desc {
    unsigned char id;
    unsigned char axis;
    unsigned char flags;
    unsigned char reserved;
    geom_i32 home;
    geom_i32 min;
    geom_i32 max;
    geom_i32 forward; /* joint delta per metre, Q16.16 */
    geom_i32 turn;    /* joint delta per radian, Q16.16 */
};

struct joint_status {
    unsigned int count;
    int bound;
    unsigned int tick;
    geom_i32 q[JOINT_MAX];
    geom_i32 target[JOINT_MAX];
};

void joint_init(void);
int joint_bind(const struct joint_desc *desc, unsigned int count);
int joint_bind_wire(const unsigned char *buf, geom_u32 len);
int joint_targets_wire(const unsigned char *buf, geom_u32 len);
int joint_set_targets(const geom_i32 *targets, unsigned int count);
int joint_move(geom_i32 distance);
int joint_turn(geom_i32 angle);
void joint_stop(void);
void joint_tick(void);
void joint_status_get(struct joint_status *out);
int joint_bound(void);
unsigned int joint_count(void);

/* 每拍最多走多少（Q16.16）。默认 0.1；机器按自己的速度改，别让"命令折算"
   冒充"机器能跑多快"。 */
void joint_set_slew(geom_i32 per_tick);

/* BSP hook: write one joint target/position.  Default is a no-op. */
void joint_hw_write(unsigned int id, geom_i32 q);

#endif
