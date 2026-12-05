#include "skill.h"

#include "mem_math.h"

/* 一米内算近；再远就是"看得见但不碍事"。 */
#define SKILL_FAR ((mem_fx)65536)
/* 前方 <0.30 就是被挡：这个距离再往前一步就要蹭上了。 */
#define SKILL_BLOCK ((mem_fx)19661)
/* cos 35°，正前扇形的一半宽。 */
#define SKILL_CONE ((mem_fx)53740)
/* 到点判定 0.35：车长 0.3，再严就变成掠过。 */
#define SKILL_ARRIVE ((mem_fx)22938)
/* 转向增益 0.9：再高就在目标附近过冲成锯齿。 */
#define SKILL_TURN_GAIN ((mem_fx)58982)
/* 偏得超过约 60°，先把车头转过来再给油。 */
#define SKILL_ALIGN ((mem_fx)32768)

static mem_fx clamp1(mem_fx v)
{
    return mem_clamp(v, -MEM_FX_ONE, MEM_FX_ONE);
}

void skill_drive(const struct skill_pose *pose, mem_u32 posed,
                 const struct skill_obs *obs, mem_u32 nobs,
                 mem_fx tx, mem_fx tz, mem_u32 mood,
                 struct skill_out *out)
{
    mem_fx dx;
    mem_fx dz;
    mem_fx dist;
    mem_fx dot;
    mem_fx cross;
    mem_fx coserr;
    mem_fx front;
    mem_fx thr;
    mem_u32 i;

    out->throttle = 0;
    out->steer = 0;
    out->front = MEM_FX_ONE;
    out->blocked = 0;
    out->arrived = 0;

    if (!posed || pose == 0)
        return;
    if (pose->fx == 0 && pose->fz == 0)
        return;

    dx = mem_sub(tx, pose->x);
    dz = mem_sub(tz, pose->z);
    dist = mem_sqrt(mem_add(mem_mul(dx, dx), mem_mul(dz, dz)));

    /* 前方扇区里最近的障碍表面。侧面与背后的不参与：它们不挡这一步。 */
    front = MEM_FX_ONE;
    for (i = 0; i < nobs && i < (mem_u32)SKILL_OBS; i++) {
        mem_fx ox = mem_sub(obs[i].x, pose->x);
        mem_fx oz = mem_sub(obs[i].z, pose->z);
        mem_fx od = mem_sqrt(mem_add(mem_mul(ox, ox), mem_mul(oz, oz)));
        mem_fx surf;
        mem_fx cos_a;
        mem_fx norm;

        if (od <= 0) {
            front = 0;
            continue;
        }
        surf = mem_sub(od, obs[i].r);
        if (surf < 0)
            surf = 0;
        cos_a = mem_div(mem_add(mem_mul(pose->fx, ox), mem_mul(pose->fz, oz)), od);
        if (cos_a < SKILL_CONE)
            continue;
        norm = mem_div(surf, SKILL_FAR);
        if (norm > MEM_FX_ONE)
            norm = MEM_FX_ONE;
        if (norm < front)
            front = norm;
    }
    out->front = front;
    out->blocked = front < SKILL_BLOCK ? 1u : 0u;

    if (dist < SKILL_ARRIVE) {
        out->arrived = 1;
        return;
    }

    if (dist <= 0) {
        /* 目标就在脚下但没判到点：给一点转向，不给油。 */
        return;
    }

    /* sin 与 cos 是相对前向的偏角。坐标约定：x 右、z 前。目标在左时
     * cross 为正，所以打方向取负号；目标在正后方时分不出左右，统一先
     * 往右打，等它转到侧面再按符号走。 */
    dot = mem_add(mem_mul(pose->fx, dx), mem_mul(pose->fz, dz));
    cross = mem_sub(mem_mul(pose->fx, dz), mem_mul(pose->fz, dx));
    if (dot < 0)
        out->steer = MEM_FX_ONE;
    else
        out->steer = clamp1(-mem_mul(mem_div(cross, dist), SKILL_TURN_GAIN));

    coserr = mem_div(dot, dist);

    switch (mood) {
    case SKILL_WORK:
        thr = MEM_FX_ONE;
        break;
    case SKILL_SEEK:
        thr = (mem_fx)45875; /* 0.70 */
        break;
    case SKILL_AVOID:
        thr = (mem_fx)-39322; /* -0.60 */
        break;
    case SKILL_SCAN:
        thr = 0; /* 原地看，不动 */
        break;
    case SKILL_REST:
    case SKILL_IDLE:
    default:
        thr = 0;
        break;
    }

    if (thr > 0) {
        /* 朝得不够正在先转过来；被挡住就停，不硬顶。 */
        if (coserr < SKILL_ALIGN)
            thr = mem_mul(thr, (mem_fx)36045); /* 0.55 */
        if (out->blocked) {
            if (front < (mem_fx)19661) /* 0.30 以内直接停 */
                thr = 0;
            else
                thr = mem_mul(thr, front);
        }
    }

    out->throttle = thr;
}
