#ifndef AEVUM_COMMON_SCHED_POLICY_H
#define AEVUM_COMMON_SCHED_POLICY_H

/*
 * 单核双类就绪队列的最小公共策略层：
 * - RT：32 级位图 + 每优先级双向链表，数值越大优先级越高；
 * - fair：静态最小堆，键为 (vruntime, 实体编号)；
 * - idle：只在 RT 和 fair 都没有 READY 实体时才返回。
 *
 * 这里只做“谁下一个跑”，不碰上下文、页表、栈或中断。
 * 实体由各内核自己持有，策略层只保存指针和队列链接。
 */

typedef unsigned char sched_u8;
typedef unsigned int sched_u32;
typedef unsigned long long sched_u64;

#define SCHED_POLICY_MAX 32u
#define SCHED_POLICY_PRIO_LEVELS 32u
#define SCHED_POLICY_NONE 0xFFu
#define SCHED_POLICY_WEIGHT_QUANTUM 64u

enum sched_policy_state {
    SCHED_POLICY_INACTIVE = 0,
    SCHED_POLICY_READY = 1,
    SCHED_POLICY_RUNNING = 2
};

typedef struct sched_entity {
    sched_u8 id;
    sched_u8 priority;      /* 0..31，数值越大越高 */
    sched_u8 rt;            /* 1 表示 RT 类 */
    sched_u8 idle;          /* 1 表示 idle 实体，不参加 RT/fair 竞争 */
    sched_u8 state;         /* enum sched_policy_state */
    sched_u8 rt_prev;
    sched_u8 rt_next;
    sched_u8 rt_prio;
    sched_u8 rt_queued;
    sched_u8 fair_pos;
    sched_u64 vruntime;
} sched_entity_t;

typedef struct sched_policy {
    sched_entity_t *entities[SCHED_POLICY_MAX];
    sched_u8 count;

    sched_u8 rt_head[SCHED_POLICY_PRIO_LEVELS];
    sched_u8 rt_tail[SCHED_POLICY_PRIO_LEVELS];
    sched_u32 rt_mask;

    sched_u8 fair_heap[SCHED_POLICY_MAX];
    sched_u8 fair_pos[SCHED_POLICY_MAX];
    sched_u8 fair_n;

    sched_u64 min_vruntime;
} sched_policy_t;

void sched_policy_init(sched_policy_t *policy, sched_entity_t **entities,
                       sched_u8 count);
void sched_policy_set_idle(sched_entity_t *entity, int idle);
void sched_policy_set_rt(sched_entity_t *entity, int rt);

/* 新实体从当前 min_vruntime 起跑；创建时调用一次。 */
void sched_policy_new(sched_policy_t *policy, sched_entity_t *entity);

/* READY/RUNNING/INACTIVE 的唯一入口；重复调用安全。 */
void sched_policy_make_ready(sched_policy_t *policy, sched_entity_t *entity);
void sched_policy_make_running(sched_policy_t *policy, sched_entity_t *entity);
void sched_policy_remove(sched_policy_t *policy, sched_entity_t *entity);

/* 选下一个 READY 实体；RT 优先，fair 次之，idle 兜底。返回 NULL 表示无。 */
sched_entity_t *sched_policy_pick(sched_policy_t *policy);

/* 只查看不摘除的同一选序，供“是否有可运行实体”检查使用。 */
sched_entity_t *sched_policy_peek(const sched_policy_t *policy);

/* 当前实体运行一个 tick 的 fair 账本；RT/idle 不记账。
 * 每 tick 记 WEIGHT_QUANTUM / weight，weight = 1 << (priority >> 2)，
 * 也就是每 4 级优先级翻一倍 CPU 份额。 */
void sched_policy_account(sched_policy_t *policy, sched_entity_t *entity);

/* 只读审计：0 表示队列结构和实体状态一致。 */
sched_u32 sched_policy_audit(const sched_policy_t *policy);

#endif
