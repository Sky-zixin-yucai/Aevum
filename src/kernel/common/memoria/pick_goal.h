#ifndef AEVUM_COMMON_SKILL_ROAM_H
#define AEVUM_COMMON_SKILL_ROAM_H

#include "pick_safe.h"

/*
 * 游荡：在没有任务的世界里，目标从哪来。
 *
 * 这一层存在的唯一理由，是不让页面替核决定去哪。它读 mood 与位姿，吐一个
 * 目标点；决定权仍然在核这一侧。纯函数：状态全在 struct roam_state 里，由
 * 调用方持有，函数本身不读全局也不分配。
 *
 * 方向只有八个，按步数哈希选，不用三角函数，也不引入随机源——同样的步数
 * 序列跑两遍，车走同一条线。
 */
#define ROAM_LEG 220    /* 一段最长走多少拍，到了就换方向 */
#define ROAM_REACH 9   /* 目标距离（米） */
#define ROAM_BACK 5    /* 退避时退多远 */

struct roam_state {
    mem_fx tx;
    mem_fx tz;
    mem_u32 have;   /* 是否已有目标 */
    mem_u32 leg;    /* 本段已经走了多少拍 */
    mem_u32 taps;   /* 总共被调用多少拍，选向的哈希输入 */
    mem_u32 turns;  /* 换过几次目标，只用于读数 */
    mem_u32 mood_last;  /* 上一拍的 mood，用来抓"刚决定休息"那一拍 */
    mem_u32 lock;   /* 目标由外面牵着，自己不换：鼠标拉着走时置 1 */
};

void roam_init(struct roam_state *r);

/*
 * speed 用来判断"真的在动"；hit 是这一步撞了没有；arrived 是技能层报的到点。
 * 任何一条成立都换目标。REST/IDLE 把目标放在脚下，车就不动。
 */
void roam_step(struct roam_state *r, const struct skill_pose *pose, mem_u32 posed,
               mem_u32 mood, mem_u32 hit, mem_u32 arrived, mem_fx bound);

#endif
