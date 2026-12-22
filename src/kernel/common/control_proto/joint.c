#include "joint.h"

#define JOINT_FXONE 65536
#define JOINT_SLEW 6554 /* 0.1 Q16.16 per 10 ms tick */

static struct {
    struct joint_desc desc[JOINT_MAX];
    geom_i32 q[JOINT_MAX];
    geom_i32 target[JOINT_MAX];
    geom_i32 slew;   /* 每拍最多走多少；默认 0.1，机器可以按自己的速度改 */
    unsigned int count;
    unsigned int tick;
    int bound;
} joint;

static geom_i32 clamp_joint(geom_i32 value, geom_i32 min, geom_i32 max)
{
    if (value < min)
        return min;
    if (value > max)
        return max;
    return value;
}

static geom_i32 qmul(geom_i32 a, geom_i32 b)
{
    return (geom_i32)(((geom_i64)a * (geom_i64)b) / JOINT_FXONE);
}

static unsigned int get_u32le(const unsigned char *p)
{
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) |
           ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

void joint_init(void)
{
    unsigned int i;

    joint.count = 0;
    joint.tick = 0;
    joint.bound = 0;
    joint.slew = JOINT_SLEW;
    for (i = 0; i < JOINT_MAX; i++) {
        joint.desc[i].id = (unsigned char)i;
        joint.desc[i].axis = JOINT_AXIS_ROTARY;
        joint.desc[i].flags = 0;
        joint.desc[i].reserved = 0;
        joint.desc[i].home = 0;
        joint.desc[i].min = 0;
        joint.desc[i].max = 0;
        joint.desc[i].forward = 0;
        joint.desc[i].turn = 0;
        joint.q[i] = 0;
        joint.target[i] = 0;
    }
}

int joint_bind(const struct joint_desc *desc, unsigned int count)
{
    unsigned int i;
    unsigned int j;

    if (desc == 0 || count == 0 || count > JOINT_MAX)
        return -1;

    for (i = 0; i < count; i++) {
        if (desc[i].min > desc[i].max)
            return -1;
        for (j = 0; j < i; j++) {
            if (desc[i].id == desc[j].id)
                return -1;
        }
    }

    joint.count = count;
    joint.bound = 1;
    /* 没走 joint_init 就 bind 的调用方（host 测试里就是这样）也得有个非零步长，
       否则 q 一步都不动，q == target 的断言会挂 */
    if (joint.slew == 0)
        joint.slew = JOINT_SLEW;
    for (i = 0; i < count; i++) {
        joint.desc[i] = desc[i];
        joint.q[i] = clamp_joint(desc[i].home, desc[i].min, desc[i].max);
        joint.target[i] = joint.q[i];
        joint_hw_write(desc[i].id, joint.q[i]);
    }
    return 0;
}

int joint_bind_wire(const unsigned char *buf, geom_u32 len)
{
    struct joint_desc desc[JOINT_MAX];
    unsigned int count;
    unsigned int i;
    geom_u32 offset = 2u;

    if (buf == 0 || len < 2u)
        return -1;
    count = buf[0];
    if (count == 0 || count > JOINT_MAX)
        return -1;
    if (len < 2u + (geom_u32)count * JOINT_DESC_WIRE)
        return -1;

    for (i = 0; i < count; i++) {
        desc[i].id = buf[offset + 0u];
        desc[i].axis = buf[offset + 1u];
        desc[i].flags = buf[offset + 2u];
        desc[i].reserved = 0;
        desc[i].home = (geom_i32)get_u32le(&buf[offset + 4u]);
        desc[i].min = (geom_i32)get_u32le(&buf[offset + 8u]);
        desc[i].max = (geom_i32)get_u32le(&buf[offset + 12u]);
        desc[i].forward = (geom_i32)get_u32le(&buf[offset + 16u]);
        desc[i].turn = (geom_i32)get_u32le(&buf[offset + 20u]);
        offset += JOINT_DESC_WIRE;
    }

    return joint_bind(desc, count);
}

int joint_targets_wire(const unsigned char *buf, geom_u32 len)
{
    geom_i32 target[JOINT_MAX];
    geom_u32 count;
    geom_u32 i;

    if (buf == 0 || len == 0 || (len % 4u) != 0u)
        return -1;
    count = len / 4u;
    if (count == 0 || count > JOINT_MAX || count != joint.count)
        return -1;

    for (i = 0; i < count; i++)
        target[i] = (geom_i32)get_u32le(&buf[i * 4u]);
    return joint_set_targets(target, count);
}

int joint_set_targets(const geom_i32 *targets, unsigned int count)
{
    unsigned int i;

    if (!joint.bound || targets == 0 || count != joint.count)
        return -1;

    for (i = 0; i < count; i++)
        joint.target[i] = clamp_joint(targets[i], joint.desc[i].min,
                                      joint.desc[i].max);
    return 0;
}

int joint_move(geom_i32 distance)
{
    unsigned int i;

    if (!joint.bound)
        return -1;
    for (i = 0; i < joint.count; i++) {
        geom_i32 delta = qmul(joint.desc[i].forward, distance);

        joint.target[i] = clamp_joint(joint.target[i] + delta,
                                      joint.desc[i].min, joint.desc[i].max);
    }
    return 0;
}

int joint_turn(geom_i32 angle)
{
    unsigned int i;

    if (!joint.bound)
        return -1;
    for (i = 0; i < joint.count; i++) {
        geom_i32 delta = qmul(joint.desc[i].turn, angle);

        joint.target[i] = clamp_joint(joint.target[i] + delta,
                                      joint.desc[i].min, joint.desc[i].max);
    }
    return 0;
}

void joint_stop(void)
{
    unsigned int i;

    for (i = 0; i < joint.count; i++) {
        joint.target[i] = joint.q[i];
        joint_hw_write(joint.desc[i].id, joint.q[i]);
    }
}

void joint_tick(void)
{
    unsigned int i;

    joint.tick++;
    if (!joint.bound)
        return;

    for (i = 0; i < joint.count; i++) {
        geom_i32 diff = joint.target[i] - joint.q[i];
        geom_i32 slew = joint.slew;

        if (diff > slew)
            joint.q[i] += slew;
        else if (diff < -slew)
            joint.q[i] -= slew;
        else
            joint.q[i] = joint.target[i];

        if (joint.q[i] != joint.target[i] || diff != 0)
            joint_hw_write(joint.desc[i].id, joint.q[i]);
    }
}

void joint_status_get(struct joint_status *out)
{
    unsigned int i;

    if (out == 0)
        return;
    out->count = joint.count;
    out->bound = joint.bound;
    out->tick = joint.tick;
    for (i = 0; i < JOINT_MAX; i++) {
        out->q[i] = joint.q[i];
        out->target[i] = joint.target[i];
    }
}

int joint_bound(void)
{
    return joint.bound;
}

/*
 * 每拍走多快。默认 0.1（10 m/s，是"命令折算"的量级，不是机器能跑的速度）。
 * 真机要按自己的身体定：S31 上取 0.005，即 0.5 m/s、28.6°/s——一步 0.3 m
 * 用 0.6 秒，眼睛能看清"它正在走过去"，而不是瞬移。
 */
void joint_set_slew(geom_i32 per_tick)
{
    if (per_tick <= 0)
        per_tick = 1;
    if (per_tick > JOINT_FXONE)
        per_tick = JOINT_FXONE;
    joint.slew = per_tick;
}

unsigned int joint_count(void)
{
    return joint.count;
}

__attribute__((weak)) void joint_hw_write(unsigned int id, geom_i32 q)
{
    (void)id;
    (void)q;
}
