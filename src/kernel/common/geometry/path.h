#ifndef AEVUM_COMMON_GEOM_PATH_H
#define AEVUM_COMMON_GEOM_PATH_H

#include "geom_types.h"
#include "arc.h"
#include "line.h"

/*
 * Kernel path executor: one bounded LINE or one bounded ARC at a time.
 *
 * The executor stores geometry and motion parameters, never a vehicle
 * throttle/steering table.  Every 100 Hz control tick advances arc length
 * s by v*dt, then derives the path point, tangent and curvature from the
 * geometry family using t=s/L.  The body layer maps those path quantities
 * to wheels or joints.  The kernel does not keep a fixed action table and
 * does not integrate path state in a page or driver.
 */
#define PATH_KIND_NONE 0
#define PATH_KIND_LINE 1
#define PATH_KIND_ARC  2

#define PATH_STATE_IDLE  0
#define PATH_STATE_RUN   1
#define PATH_STATE_DONE  2
#define PATH_STATE_FAULT 3
#define PATH_STATE_HOLD  4

#define PATH_FAULT_NONE    0
#define PATH_FAULT_GEOM    1
#define PATH_FAULT_SPEED   2
#define PATH_FAULT_TIMEOUT 3

#define PATH_DT 655            /* 100 Hz, Q16.16 seconds */
#define PATH_MAX_SPEED 327680  /* 5 m/s */
#define PATH_DEFAULT_TIMEOUT 6000

struct path_line_params {
    geom_i32 x0;
    geom_i32 z0;
    geom_i32 x1;
    geom_i32 z1;
    geom_i32 speed;
    geom_i32 tol;
    geom_i32 timeout;
};

struct path_arc_params {
    geom_i32 cx;
    geom_i32 cz;
    geom_i32 r;
    geom_i32 a0;
    geom_i32 sweep;
    geom_i32 speed;
    geom_i32 tol;
    geom_i32 timeout;
};

struct path_status {
    int kind;
    int state;
    int fault;
    geom_i32 tick;
    geom_i32 s;
    geom_i32 t;
    geom_i32 length;
    geom_i32 x;
    geom_i32 z;
    geom_i32 dx;
    geom_i32 dz;
    geom_i32 kappa;
    geom_i32 speed;
    geom_i32 tol;
};

int path_line_start(const struct path_line_params *params);
int path_arc_start(const struct path_arc_params *params);
int path_start(int kind, const geom_i32 *values, int count);
void path_step(void);
void path_clear(void);
void path_hold(void);
int path_has_status(void);
void path_status_get(struct path_status *out);

#endif
