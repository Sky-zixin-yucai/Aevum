#ifndef AEVUM_COMMON_MEMORIA_MEM_BODY_H
#define AEVUM_COMMON_MEMORIA_MEM_BODY_H

#include "base_types.h"

/*
 * 身体。核里已有的 energy 是记忆层的存活能量，drive 里的 energy 是核对自己
 * 状态的估计；这里的是第三种东西：外面那具身体真正还剩多少力气，以及它被
 * 撞坏了多少。
 *
 * 做成独立模块是为了让"可损伤"先立住。没有它，行为核永远在估计一个不会
 * 变坏的世界：跑多久都不累，撞多少次都不疼，于是任何"学得更会做事"都没有
 * 可以对齐的真值。有了它，drives[energy] 与 body.energy 的差就是一个现成的
 * 误差信号，后面接预测头时不必再造一个。
 *
 * 三条约定：
 *   - 损伤不可逆。碰撞留下 damage，damage 抬高单位消耗、压低回血上限，只能
 *     缓慢偿还，不能靠休息抹掉。
 *   - 力竭即锁。energy 见底就 collapsed，此时身体拒绝做功——调用方就算还
 *     想喂 effort，也推不动。这比"调用方记得停"可靠。
 *   - 全部定点、状态静态、无依赖，和核其余部分一致。
 */

#define MEM_BODY_MAGIC 0x59444F42u   /* "BODY" */
#define MEM_BODY_VERSION 1u

/* 每步的消耗与恢复，10 Hz 下的时间尺度写在这里。 */
#define MEM_BODY_DRAIN ((mem_fx)55)          /* 全速 1190 步见底，约两分钟 */
#define MEM_BODY_REST ((mem_fx)164)          /* 完全静止 400 步回满，约四十秒 */
#define MEM_BODY_IDLE_EFFORT ((mem_fx)6554)  /* 低于 0.10 才算停下来休息 */
#define MEM_BODY_DAMAGE_LOAD ((mem_fx)32768) /* damage 每 1.0 让消耗再翻一倍 */
#define MEM_BODY_CAP_LOSS ((mem_fx)32768)    /* damage 每 1.0 让上限掉一半 */

/* 一次碰撞：立刻扣掉的力气，与留下的疤。impact 是 0..1 的强度。 */
#define MEM_BODY_HIT_COST ((mem_fx)7864)     /* 0.12 */
#define MEM_BODY_HIT_DAMAGE ((mem_fx)3932)   /* 0.06 */

/* 力竭之后要回到这个水位才允许再做功，否则会一格一格地跳起来又倒下。 */
#define MEM_BODY_WAKE ((mem_fx)19661)        /* 0.30 */

struct mem_body {
    mem_fx energy;      /* 0..cap */
    mem_fx damage;      /* 0..1，不可逆 */
    mem_fx cap;         /* 当前上限，damage 抬起来之后掉下去 */
    mem_fx effort;      /* 上一步实际做功的强度，0..1 */
    mem_u32 steps;
    mem_u32 hits;       /* 受过的碰撞次数 */
    mem_u32 collapses;  /* 力竭次数 */
    mem_u8 collapsed;   /* 1 = 锁住，不接受做功 */
    mem_u8 pad[3];
};

void mem_body_init(void);
const struct mem_body *mem_body_get(void);

/*
 * 走一步。effort 是这一步做了多少功（0 停着，1 全速），impact 是这一步撞上
 * 什么（0 没撞，1 全速撞）。力竭锁定时 effort 会被忽略。
 */
const struct mem_body *mem_body_step(mem_fx effort, mem_fx impact);

/*
 * 六态到做功强度的映射，和 mem_npc 的状态编号一一对应：
 * 停着不耗，待机略耗，环视与趋近渐增，专注最耗，退避也很费劲。
 */
mem_fx mem_body_effort_for_mood(mem_u32 mood);

/*
 * 把行为层选中的意图交给身体结账，返回这一步真正能执行的意图：身体锁住
 * 时一律降成休息，否则原样放行。调用顺序是 npc 选态、身体结账、gate 收口，
 * 这样"想干"和"干得动"是两件事，后者有否决权。
 */
mem_u32 mem_body_gate(mem_u32 mood);

/* 快照。和主检查点、体检块各自独立，三者版本号互不牵连。 */
struct mem_body_head {
    mem_u32 magic;
    mem_u32 version;
    mem_u32 bytes;
    mem_u32 crc;
};

#define MEM_BODY_BYTES ((mem_u32)(sizeof(struct mem_body_head) + \
                                  sizeof(struct mem_body)))

mem_u32 mem_body_bytes(void);
mem_u32 mem_body_save(void *dst, mem_u32 cap);
int mem_body_restore(const void *src, mem_u32 len);

#endif
