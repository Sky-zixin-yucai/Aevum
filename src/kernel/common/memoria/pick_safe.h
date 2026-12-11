#ifndef AEVUM_COMMON_SKILL_SKILL_H
#define AEVUM_COMMON_SKILL_SKILL_H

#include "base_types.h"

/*
 * 位姿 + 目标 + 障碍 → 油门与方向。
 *
 * 纯函数：不读全局、不写全局、不分配、不知道车长什么样。同一组输入永远
 * 同一组输出，所以它可以被穷举测试，也可以被放在核里、桥里或页面里而不
 * 改变行为。车与场地由调用方描述，这一层只做"往哪走、敢不敢走"。
 *
 * 朝向用前向单位向量而不是角度：少一次三角函数，也少一处坐标约定之争。
 * 调用方把 heading 算成 (cos, sin) 交进来即可。
 *
 * 意图用六个数，与 mem_npc 的六态同值；这里刻意不 include 核，免得技能层
 * 被核的头文件绑住。test 里有一条断言钉住两者相等。
 */
enum skill_mood {
    SKILL_REST = 0,
    SKILL_IDLE = 1,
    SKILL_SCAN = 2,
    SKILL_SEEK = 3,
    SKILL_WORK = 4,
    SKILL_AVOID = 5
};

#define SKILL_OBS 64

struct skill_obs {
    mem_fx x;
    mem_fx z;
    mem_fx r; /* 半径 */
};

struct skill_pose {
    mem_fx x;
    mem_fx z;
    mem_fx fx; /* 前向单位向量 */
    mem_fx fz;
};

/*
 * 避障的本能状态。三个字段是防抖，两个是习惯化：
 * 没有 hold，车在阈值上会左右抽；没有 gain，同一块石头会越躲越敷衍。
 */
struct skill_avoid {
    mem_u32 hold;  /* 侧别锁定剩余拍，0 表示这一拍可以重新选 */
    mem_u32 stuck; /* 危险度连续没有缓解的拍数 */
    mem_u32 hard;  /* 连续处于危情的总拍数，够了就脱困 */
    mem_u32 calm;  /* 连续安全的拍数，用来恢复 gain */
    mem_u32 back;  /* 倒退锁剩余拍：贴到刹车线以内就连着退几拍 */
    mem_fx spin;   /* 目标落到正后方时锁定的打舵方向，0 表示还没选 */
    int side;      /* -1 往左，+1 往右，0 未定 */
    mem_fx gain;   /* 对这一侧的习惯化增益，0.35..1.0 */
    mem_fx last;   /* 上一拍最近表面距离 */
    /*
     * 摆正。和避障放在同一个状态里，因为它们是同一个本能的两种走法：
     * 沿弧蹭过去，还是停住把车正过来再直线走。选哪种按场景算，不写死。
     */
    mem_u32 turn;      /* 0 空闲，1 停，2 走 */
    mem_u32 turn_hold; /* 还要停几拍 */
    mem_u32 turn_cnt;  /* 还要走几拍 */
    mem_u32 turn_cool; /* 走完冷却，防止在原地反复摆 */
    int turn_dir;      /* +1 前进，-1 后退 */
    mem_fx turn_steer; /* 摆正后的方向 */
};

void skill_avoid_init(struct skill_avoid *a);

struct skill_out {
    mem_fx throttle; /* -1..1，负为后退 */
    mem_fx steer;    /* -1..1，正为右 */
    mem_fx front;    /* 前方扇区最近的表面距离，归一化 0..1；无遮挡给 1.0 */
    mem_fx gain;     /* 本拍避障实际用的增益，只读，供读数 */
    mem_u8 blocked;
    mem_u8 arrived;
};

/*
 * posed 为 0 时一律不动：没有位姿就没有"往哪走"。
 * nobs 超过 SKILL_OBS 的部分忽略，不分配。
 * av 为 0 时按刚初始化的状态算，等价于"没有记忆的一拍"。
 */
void skill_drive(const struct skill_pose *pose, mem_u32 posed,
                 const struct skill_obs *obs, mem_u32 nobs,
                 mem_fx tx, mem_fx tz, mem_u32 mood,
                 struct skill_avoid *av, struct skill_out *out);

#endif
