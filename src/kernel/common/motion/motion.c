#include "motion.h"

#define MOTION_PI_2 102943  /* pi/2 in Q16.16 radians */

static struct {
    struct goal current;
    struct goal queue[MOTION_QUEUE_MAX];
    unsigned char qhead;
    unsigned char qtail;
    unsigned char qcount;
    geom_u32 last_id;
    unsigned char state;
    unsigned char fault;
    geom_i32 yaw;
    geom_i32 start_yaw;
    geom_i32 sweep;
} motion;

static geom_i32 timeout_for(geom_i32 length, geom_i32 speed)
{
    geom_i64 ticks;

    if (speed <= 0)
        return MOTION_MAX_TIMEOUT;

    ticks = geom_div64((geom_i64)length * 100, (geom_i64)speed) + 200;
    if (ticks > MOTION_MAX_TIMEOUT)
        return MOTION_MAX_TIMEOUT;
    return (geom_i32)ticks;
}

static void goal_copy(struct goal *dst, const struct goal *src)
{
    geom_u32 i;

    dst->id = src->id;
    dst->ttl_ms = src->ttl_ms;
    dst->kind = src->kind;
    dst->flags = src->flags;
    dst->count = src->count;
    for (i = 0; i < src->count && i < GOAL_MAX_PARAMS; i++) {
        dst->params[i].type = src->params[i].type;
        dst->params[i].len = src->params[i].len;
        dst->params[i].value = src->params[i].value;
    }
}

static void queue_clear(void)
{
    motion.qhead = 0;
    motion.qtail = 0;
    motion.qcount = 0;
}

static void queue_push(const struct goal *goal)
{
    goal_copy(&motion.queue[motion.qtail], goal);
    motion.qtail = (unsigned char)((motion.qtail + 1u) % MOTION_QUEUE_MAX);
    motion.qcount++;
}

static void queue_pop(struct goal *goal)
{
    goal_copy(goal, &motion.queue[motion.qhead]);
    motion.qhead = (unsigned char)((motion.qhead + 1u) % MOTION_QUEUE_MAX);
    motion.qcount--;
}

static void current_pose(geom_i32 *x, geom_i32 *z, geom_i32 *dx, geom_i32 *dz)
{
    struct path_status st;

    path_status_get(&st);
    if (st.length > 0 && st.kind != PATH_KIND_NONE) {
        *x = st.x;
        *z = st.z;
        *dx = st.dx;
        *dz = st.dz;
    } else {
        *x = 0;
        *z = 0;
        *dx = FXONE;
        *dz = 0;
    }
}

static int start_move(const struct goal *goal, geom_i32 x, geom_i32 z,
                      geom_i32 dx, geom_i32 dz)
{
    struct path_line_params p;
    geom_i32 distance = goal_param_i32(goal, GOAL_PARAM_DISTANCE, 0);

    if (distance <= 0)
        return -1;

    p.x0 = x;
    p.z0 = z;
    p.x1 = x + fx_mul(dx, distance);
    p.z1 = z + fx_mul(dz, distance);
    p.speed = MOTION_SPEED;
    p.tol = MOTION_TOL;
    p.timeout = timeout_for(distance, p.speed);

    motion.start_yaw = motion.yaw;
    motion.sweep = 0;
    return path_line_start(&p) ? 0 : -1;
}

static int start_turn(const struct goal *goal, geom_i32 x, geom_i32 z,
                      geom_i32 dx, geom_i32 dz)
{
    struct path_arc_params p;
    struct arc2 arc;
    geom_i32 sweep = goal_param_i32(goal, GOAL_PARAM_ANGLE, 0);
    geom_i32 radius = goal_param_i32(goal, GOAL_PARAM_RADIUS,
                                     MOTION_TURN_RADIUS);

    if (sweep == 0 || radius <= 0)
        return -1;

    p.r = radius;
    p.a0 = 0;
    p.sweep = sweep;
    p.speed = MOTION_SPEED;
    p.tol = MOTION_TOL;

    if (sweep > 0) {
        /* CCW: centre is on the left normal, start angle is yaw - 90 deg. */
        p.cx = x - fx_mul(dz, radius);
        p.cz = z + fx_mul(dx, radius);
        p.a0 = motion.yaw - MOTION_PI_2;
    } else {
        /* CW: centre is on the right normal, start angle is yaw + 90 deg. */
        p.cx = x + fx_mul(dz, radius);
        p.cz = z - fx_mul(dx, radius);
        p.a0 = motion.yaw + MOTION_PI_2;
    }

    arc.cx = p.cx;
    arc.cz = p.cz;
    arc.r = p.r;
    arc.a0 = p.a0;
    arc.sweep = p.sweep;
    p.timeout = timeout_for(arc2_length(&arc), p.speed);

    motion.start_yaw = motion.yaw;
    motion.sweep = sweep;
    return path_arc_start(&p) ? 0 : -1;
}

static int start_drive(geom_i32 x, geom_i32 z, geom_i32 dx, geom_i32 dz)
{
    struct path_line_params p;

    p.x0 = x;
    p.z0 = z;
    p.x1 = x + fx_mul(dx, MOTION_DRIVE_LENGTH);
    p.z1 = z + fx_mul(dz, MOTION_DRIVE_LENGTH);
    p.speed = MOTION_SPEED;
    p.tol = MOTION_TOL;
    p.timeout = MOTION_DRIVE_TIMEOUT;

    motion.start_yaw = motion.yaw;
    motion.sweep = 0;
    return path_line_start(&p) ? 0 : -1;
}

static int start_goal(const struct goal *goal)
{
    geom_i32 x, z, dx, dz;

    goal_copy(&motion.current, goal);
    motion.fault = GOAL_FAULT_NONE;

    if (goal->kind == GOAL_KIND_STOP || goal->kind == GOAL_KIND_HOLD) {
        path_hold();
        motion.state = GOAL_STATE_HOLD;
        motion.sweep = 0;
        return 0;
    }

    current_pose(&x, &z, &dx, &dz);

    switch (goal->kind) {
    case GOAL_KIND_MOVE:
        if (start_move(goal, x, z, dx, dz) != 0)
            return -1;
        break;
    case GOAL_KIND_TURN:
    case GOAL_KIND_ORBIT:
        if (start_turn(goal, x, z, dx, dz) != 0)
            return -1;
        break;
    case GOAL_KIND_DRIVE:
        if (start_drive(x, z, dx, dz) != 0)
            return -1;
        break;
    default:
        motion.fault = GOAL_FAULT_UNSUPPORTED;
        return -1;
    }

    motion.state = GOAL_STATE_RUN;
    return 0;
}

void motion_init(void)
{
    path_clear();
    motion.current.id = 0;
    motion.current.kind = 0;
    motion.last_id = 0;
    motion.state = GOAL_STATE_IDLE;
    motion.fault = GOAL_FAULT_NONE;
    motion.yaw = 0;
    motion.start_yaw = 0;
    motion.sweep = 0;
    queue_clear();
}

int motion_submit(const struct goal *goal)
{
    if (goal == 0 || goal->id == 0)
        return -1;

    if (motion.last_id != 0 &&
        (geom_i32)(goal->id - motion.last_id) <= 0)
        return -2;

    motion.last_id = goal->id;

    if ((goal->flags & GOAL_FLAG_APPEND) != 0 &&
        motion.state == GOAL_STATE_RUN) {
        if (motion.qcount >= MOTION_QUEUE_MAX)
            return -3;
        queue_push(goal);
        return 0;
    }

    queue_clear();
    if (start_goal(goal) != 0) {
        motion.state = GOAL_STATE_REJECTED;
        if (motion.fault == GOAL_FAULT_NONE)
            motion.fault = GOAL_FAULT_BAD_PARAM;
        return -1;
    }
    return 0;
}

void motion_tick(void)
{
    struct path_status st;

    if (motion.state != GOAL_STATE_RUN)
        return;

    path_step();
    path_status_get(&st);

    if (motion.current.kind == GOAL_KIND_TURN ||
        motion.current.kind == GOAL_KIND_ORBIT) {
        motion.yaw = motion.start_yaw + fx_mul(motion.sweep, st.t);
    }

    if (st.state == PATH_STATE_DONE) {
        motion.state = GOAL_STATE_DONE;
        if (motion.qcount > 0) {
            struct goal next;

            queue_pop(&next);
            if (start_goal(&next) != 0) {
                motion.state = GOAL_STATE_REJECTED;
                if (motion.fault == GOAL_FAULT_NONE)
                    motion.fault = GOAL_FAULT_BAD_PARAM;
            }
        }
        return;
    }

    if (st.state == PATH_STATE_FAULT) {
        motion.state = GOAL_STATE_REJECTED;
        motion.fault = st.fault == PATH_FAULT_TIMEOUT ? GOAL_FAULT_TIMEOUT
                                                       : GOAL_FAULT_GEOM;
    }
}

void motion_hold(void)
{
    path_hold();
    motion.state = GOAL_STATE_HOLD;
    motion.fault = GOAL_FAULT_NONE;
}

void motion_status_get(struct motion_status *out)
{
    struct path_status st;

    if (out == 0)
        return;

    path_status_get(&st);
    out->goal_id = motion.current.id;
    out->state = motion.state;
    out->kind = motion.current.kind;
    out->fault = motion.fault;
    out->path_kind = (unsigned char)st.kind;
    out->tick = (geom_u32)st.tick;
    out->x = st.x;
    out->z = st.z;
    out->yaw = motion.yaw;
    out->dx = st.dx;
    out->dz = st.dz;
    out->kappa = st.kappa;
    out->speed = st.speed;
    out->s = st.s;
    out->length = st.length;
}
