#include "roam.h"

/* 八向单位向量，Q16.16。0.7071 → 46341。 */
static const mem_fx ROAM_DIR[8][2] = {
    { 65536, 0 },      { 46341, 46341 },  { 0, 65536 },      { -46341, 46341 },
    { -65536, 0 },     { -46341, -46341 }, { 0, -65536 },    { 46341, -46341 }
};

void roam_init(struct roam_state *r)
{
    r->tx = 0;
    r->tz = 0;
    r->have = 0;
    r->leg = 0;
    r->taps = 0;
    r->turns = 0;
}

void roam_step(struct roam_state *r, const struct skill_pose *pose, mem_u32 posed,
               mem_u32 mood, mem_u32 hit, mem_u32 arrived, mem_fx bound)
{
    mem_u32 need;
    mem_u32 k;

    r->leg++;
    r->taps++;

    if (!posed || pose == 0)
        return;

    need = 0;
    if (!r->have)
        need = 1;
    else if (arrived || hit)
        need = 1; /* 到点或撞了都换一处，不许顶着走 */
    else if (r->leg >= ROAM_LEG)
        need = 1;
    if (!need)
        return;

    if (mood == SKILL_REST || mood == SKILL_IDLE) {
        /* 目标放在脚下：技能层判到点，车就停。 */
        r->tx = pose->x;
        r->tz = pose->z;
    } else if (mood == SKILL_SCAN) {
        /* 三点外放到右侧，只转不走。右向量 = (fz, -fx)。 */
        r->tx = pose->x + mem_mul((mem_fx)196608, pose->fz);
        r->tz = pose->z - mem_mul((mem_fx)196608, pose->fx);
    } else if (mood == SKILL_AVOID) {
        r->tx = pose->x - mem_mul((mem_fx)327680, pose->fx);
        r->tz = pose->z - mem_mul((mem_fx)327680, pose->fz);
    } else {
        /* 步数哈希选向：同一段步数序列走同一条线，没有随机源。 */
        k = (r->taps + r->turns * 7919u) * 2654435761u;
        k = (k >> 29) & 7u;
        r->tx = pose->x + mem_mul((mem_fx)589824, ROAM_DIR[k][0]);
        r->tz = pose->z + mem_mul((mem_fx)589824, ROAM_DIR[k][1]);
    }

    /* 目标一律收进场地内：游荡是在世界里游荡，不是往墙上撞。 */
    if (r->tx > bound)
        r->tx = bound;
    if (r->tx < -bound)
        r->tx = -bound;
    if (r->tz > bound)
        r->tz = bound;
    if (r->tz < -bound)
        r->tz = -bound;

    r->have = 1;
    r->leg = 0;
    r->turns++;
}
