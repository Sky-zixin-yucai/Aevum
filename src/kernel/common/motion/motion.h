#ifndef AEVUM_COMMON_MOTION_MOTION_H
#define AEVUM_COMMON_MOTION_MOTION_H

#include "fixed.h"
#include "goal.h"
#include "path.h"

/*
 * Motion turns an external goal into a bounded geometry path.  It owns the
 * current goal, the latest-wins replacement rule and the small append queue.
 * Geometry stays in common/geometry; this layer only decides which line or
 * arc to hand to the path executor, and where the next goal starts.
 */
#define MOTION_SPEED        (FXONE * 3 / 10)  /* 0.30 m/s policy speed */
#define MOTION_TURN_RADIUS  (FXONE / 2)       /* 0.50 m policy radius */
#define MOTION_TOL          (FXONE / 100)     /* 0.01 m */
#define MOTION_QUEUE_MAX    4u
#define MOTION_DRIVE_LENGTH (FXONE * 1000)    /* 1000 m bounded safety rail */
#define MOTION_DRIVE_TIMEOUT 1000000          /* 10000 s at 100 Hz */
#define MOTION_MAX_TIMEOUT  6000

struct motion_status {
    geom_u32 goal_id;
    unsigned char state;
    unsigned char kind;
    unsigned char fault;
    unsigned char path_kind;
    geom_u32 tick;
    geom_i32 x;
    geom_i32 z;
    geom_i32 yaw;
    geom_i32 dx;
    geom_i32 dz;
    geom_i32 kappa;
    geom_i32 speed;
    geom_i32 s;
    geom_i32 length;
};

void motion_init(void);
int motion_submit(const struct goal *goal);
void motion_tick(void);
void motion_hold(void);
void motion_status_get(struct motion_status *out);

#endif
