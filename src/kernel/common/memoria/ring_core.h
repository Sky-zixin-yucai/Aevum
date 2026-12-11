#ifndef AEVUM_COMMON_MEMORIA_MEM_CORE_H
#define AEVUM_COMMON_MEMORIA_MEM_CORE_H

#include "ring.h"
#include "pick_safe.h"
#include "apply_act.h"
#include "cap_ring.h"

/*
 * 主干的一个实例：一条固定的拍流程，所有状态都在这里。
 *
 * 语言核（bp/att）与行为核（memoria/act）不是两个模块，是同一套机制的两个
 * head：一张定点权重表 + 一个前向 + 一个更新。这一层让它们共用同一条拍、
 * 同一个实例、同一份 .state，而不是各自被调用方拼装。
 *
 * 一拍的固定顺序（没有第二条路，也没有开关）：
 *
 *   感知：ctx 字 → [语言] bp／att        → next_word（出口一：说/写）
 *   状态：senses → [记忆] memoria        → drives
 *   姿态：drives → [行为] mem_npc        → mood／gain／urgency
 *   目标：mood+位姿 → [游荡] roam        → tx,tz
 *   决策：feat → [动作] act              → 意图
 *   安全：位姿+目标+心情 → [本能] skill  → 油门与方向（出口二：动）
 *
 * 环节不设开关：调用就是一次完整的架构，六环的输入必须齐。缺任何一段
 * （窗口不够 BP_CTX、没有位姿、没有 17 维特征）都视为不合法调用，整拍不跑
 * 半套，trace 记 invalid 返回。
 *
 * 心情与目标不进入参：它们分别是行为层与游荡层的输出，属于主干自己的判断。
 * 调用方只提供世界：世界量、字窗口、世界特征、位姿与障碍。
 *
 * 状态的归属：本能的 skill_avoid、行为层的 mem_npc、游荡的 roam_state、
 * 节拍的 mem_tick 都由 core 持有。一个实例只有一个避障状态、一次巡航、
 * 一个节拍计数。
 */

struct core_in {
    /*
     * 记忆：MEM_IN_EXT 个通道。世界那一部分由外设给（时间相位、负荷、疼）；
     * 其中 ch[11] 偏置口由主干自己写——它是"刚被奖励的余味"与本拍进度的
     * 合成，属于主干记账，不是世界量。外设填的值会被覆盖。
     */
    const struct mem_input *senses;

    /* 本拍进度：到目标距离的变化，Q16.16，约 -0.12..0.12。车的运动学量。 */
    mem_fx prog;

    /* 语言：ctx 是最近 BP_CTX 个字 id（越靠后越新）。target 为 (unsigned)-1 表示只前向不学。 */
    const unsigned short *ctx;
    unsigned int nctx;
    unsigned int target;

    /* 动作：ACT_IN 维世界特征（方位、距离、目标进度、三路净空）。 */
    const mem_fx *feat;
    mem_u32 nfeat;

    /* 动作头接管比例，0..65536（1.0）。0 就是原驱动器默认：只学不说。 */
    mem_fx act_mix;

    /* 本能：位姿与障碍。 */
    const struct skill_pose *pose;
    mem_u32 posed;
    const struct skill_obs *obs;
    mem_u32 nobs;

    /* 这一拍撞了没有：游荡层用它换方向。 */
    mem_u32 hit;
    /* 场地半径，Q16.16（米）。0 表示用默认 20 米。 */
    mem_fx bound;
};

/* 本拍油门/方向由谁定。司机默认 mix=0，只有技能层说话；mix>0 时动作头按比例混进来。 */
#define CORE_SRC_SKILL 1u /* 技能层独自定动作（原驱动器的默认） */
#define CORE_SRC_MIX 2u   /* 技能层与动作头按比例混合，并由技能层限幅 */

struct core_out {
    struct mem_report mem; /* 记忆核本拍报告；没跑时清零 */
    const mem_fx *score;   /* 语言核分数，BP_OUT 路，只读；下一拍前有效 */
    unsigned int nscore;
    unsigned int next_word; /* 采样出的下一个字；语言环节没跑时为 0 */
    struct act_out act;     /* 动作核本拍意图 */
    struct skill_out inst;  /* 本能本拍输出 */
    mem_u8 mood;            /* 行为层本拍心情（mem_npc_mood_name 可读） */
    mem_fx mood_gain;       /* 注意力增益，0.85..1.15 */
    mem_fx urgency;         /* 选择的确定度，0..1 */
    mem_fx tx;              /* 本拍实际用的目标点（来自游荡层） */
    mem_fx tz;
    mem_fx throttle; /* 最终出口，-1..1 */
    mem_fx steer;    /* 最终出口，-1..1，正为右 */
    mem_u8 source;   /* CORE_SRC_* */
};

/*
 * 建这个唯一实例。重复调用是幂等的（只跑一次），不会把状态清掉。
 * 要清空请用 core_reset。
 */
void core_init(void);
void core_reset(void);

/* 跑一拍。in 与 out 都不能为空；out 每拍整体重写，不做累积。 */
void core_step(const struct core_in *in, struct core_out *out);

/*
 * 牵着走：目标由外设定，游荡层不再自己换，心情强制为 SEEK。
 * 原驱动器的 goal/free 命令就是这个语义——伸手把车挪一下，不是替核做决定。
 */
void core_goal_set(mem_fx tx, mem_fx tz);
void core_goal_free(void);
mem_u32 core_goal_locked(void);

/* 采样参数，直接透传给 bp_pick。temp_q 是 65536 表示 1.0，topk 为 0 不截断。 */
void core_set_pick(int temp_q, unsigned int topk);

/*
 * 节拍：把外面的可变帧率换成等距一拍（mem_tick 的实例也收进 core）。
 * core_tick_init 定基频与单次最多补几步；core_sync 返回这拍该跑几步，
 * 0 表示还不够一步。时钟必须单调。
 */
void core_tick_init(mem_u32 hz, mem_u32 catchup);
mem_u32 core_sync(mem_u64 now_us);
mem_u64 core_tick_lag(mem_u64 now_us);

/* 奖励：把本拍奖励交给动作核与行为层结算。骨架上不替调用方决定奖励从哪来。 */
void core_reward(mem_fx reward);
void core_episode_end(void);

/*
 * 容量：一个实例只有一份容量，成长与回收都是两边同一拍。
 * core_cap 只读；core_cap_grow 两边各长一格；core_cap_widen 两边各宽一倍；
 * core_cap_recycle 两边同时回收。回收不在 core_step 里自动触发——
 * 什么时候收是外设的节奏，怎么收是主干的规则。
 */
void core_cap(struct mem_cap *c);
mem_u32 core_cap_grow(void);
mem_u32 core_cap_widen(void);
void core_cap_recycle(void);

/* 走过的拍数。 */
mem_u32 core_steps(void);

/*
 * 最近一拍各环节跑没跑，形如 "lang=1 mem=1 npc=1 act=0 inst=1 src=1"。
 * 用途只有一个：核对流程有没有被壳偷偷跳过。
 */
const char *core_trace(void);

/*
 * 一个实例一份 .state。容器自带魔数与总长，各段长度写进头、整体 crc：
 *   [头][记忆 MCPK][语言 bp 块][动作 act 块][本能状态]
 * 装载时逐项核对字节数，尺寸对不上直接拒绝——不做跨宽度迁移。
 * 返回值：core_save 写到 dst 的字节数（容量不够返回 0）；
 *        core_load 成功 0，大小／魔数／crc 不符返回 -1。
 */
#define CORE_STATE_MAGIC 0x5052434Du /* "MCRP" */
#define CORE_STATE_VERSION 1u

mem_u32 core_size(void);
mem_u32 core_save(void *dst, mem_u32 cap);
int core_load(const void *src, mem_u32 len);
/* 最近一次 core_load 为什么失败：ok / short / magic / length / inst-size /
 * segment-size / crc / mem-restore / lang-set / act-set / inst-len。 */
const char *core_load_why(void);

#endif
