#ifndef MEM_LEARN_HUB_H
#define MEM_LEARN_HUB_H

#include "base_types.h"

/*
 * 学习只有一个口。
 *
 * 原来"这一下是好是坏"要分别交给三处：act_credit、mem_npc_credit，
 * 还有记忆核自己在 mem_step 里的 Hebbian。调用方得记住谁收、谁不收，
 * 漏一处那个技能就学不动。
 *
 * 现在合成一个请求：给一个值、给一个范围，里面三处一起结账，
 * 效果就是几个技能同时前进——这正是一个行为模型该有的样子。
 * 记忆核的权重更新仍由它自己在 mem_step 内完成，这里不重复记，
 * 只在范围里声明"这次事件与记忆有关"，由核在下一拍取用。
 */

#define MEM_LEARN_ACT 1u  /* 动作核的资格迹与价值 */
#define MEM_LEARN_MOOD 2u /* 行为层"什么感觉配什么心情"的评分 */
#define MEM_LEARN_MEM 4u  /* 记忆核：事件标记，权重由核自己更新 */
#define MEM_LEARN_LANG 8u /* 语言核：这一拍的窗口与真值字（bp_train） */
#define MEM_LEARN_ALL (MEM_LEARN_ACT | MEM_LEARN_MOOD | MEM_LEARN_MEM)

struct mem_learn_req {
    mem_fx value;              /* -1..1，这一下有多好（负为坏） */
    mem_u32 scope;             /* MEM_LEARN_* 位组合；0 当作 ALL */
    const unsigned short *ctx; /* 仅 LANG：这一拍的窗口 */
    unsigned int tgt;          /* 仅 LANG：真值字；(unsigned)-1 表示没有 */
};

/* 一次请求，三家一起结账。空指针或范围为空都不做任何事。 */
void mem_learn_apply(const struct mem_learn_req *req);

/* 这一拍有没有被要求"与记忆有关"。核在自己的更新里读它。 */
mem_u32 mem_learn_mem_flag(void);

/* 清零，用于复位。 */
void mem_learn_reset(void);

#endif
