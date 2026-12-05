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
    r->mood_last = 0xFFFFFFFFu;   /* 没有 mood 跟它相同，第一拍必换 */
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

    /*
     * 休息：目标就是此刻的脚下，而且每一拍都跟着脚下走。只设一次不够——
     * 车带着速度冲过去，人还没停稳点位就成了"到过的地方"，下一拍又变成
     * 追一个旧坐标。跟住脚下，技能层才会一直判到点，车才真的收住。
     */
    if (mood == SKILL_REST || mood == SKILL_IDLE) {
        r->mood_last = mood;
        r->tx = pose->x;
        r->tz = pose->z;
        r->have = 1;
        r->leg = 0;
        return;
    }

    need = 0;
    if (!r->have)
        need = 1;
    /*
     * mood 换了就重挑目标。少了这一条，刚决定休息的那一拍车还冲着上一个
     * 点位开，要等它开到了才认账——看上去就是"累了也不停"。
     */
    if (mood != r->mood_last) {
        r->mood_last = mood;
        need = 1;
    }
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
        /*
         * 步数哈希选向：同一段步数序列走同一条线，没有随机源。
         * 只在前方半圆里选——车在跑，不是站着转身。三个方向里挑不到就
         * 沿用它背后那个，让车有个明确的去处而不是原地掉头。
         */
        mem_u32 n;

        k = 0;
        for (n = 0; n < 8; n++) {
            mem_u32 c = ((r->taps + r->turns * 7919u + n * 2246822519u) *
                         2654435761u) >> 29 & 7u;
            k = c;
            if (ROAM_DIR[c][0] * pose->fx + ROAM_DIR[c][1] * pose->fz > 0)
                break;
        }
        r->tx = pose->x + mem_mul((mem_fx)589824, ROAM_DIR[k][0]);
        r->tz = pose->z + mem_mul((mem_fx)589824, ROAM_DIR[k][1]);
    }

    /*
     * 收边只针对"要去的地方"。休息时目标就是脚下，脚一定在场内，被截到
     * 边界反倒变成"往墙边开五米"——那正是累了也停不下来的样子。
     */
    if (mood != SKILL_REST && mood != SKILL_IDLE) {
        if (r->tx > bound)
            r->tx = bound;
        if (r->tx < -bound)
            r->tx = -bound;
        if (r->tz > bound)
            r->tz = bound;
        if (r->tz < -bound)
            r->tz = -bound;
    }

    r->have = 1;
    r->leg = 0;
    r->turns++;
}
