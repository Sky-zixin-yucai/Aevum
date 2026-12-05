#ifndef AEVUM_COMMON_MEMORIA_MEM_LEX_H
#define AEVUM_COMMON_MEMORIA_MEM_LEX_H

#include "mem_body.h"
#include "mem_types.h"
#include "memoria.h"

/*
 * 词元：给核自己的状态起名字，并且保证名字是真的。
 *
 * mem_voice 是"状态→一句话"，谁都能这么说而不必为它负责。词元绑定反过来：
 * 每个词先有一个由核自己的量决定的真值条件，条件不成立就不许说。饿要
 * energy 真的掉下去，挡要身体真的又挨了一下。这样话不是贴在行为外面的
 * 注释，而是行为的一个读数——说错了就是读数错了，能查。
 *
 * 核不知道自己有没有动、有没有到，那是位姿的事，位姿在技能层。所以"走"
 * "到"带一个前提：外部必须声明这一拍有位姿，否则这两个词一律不成立。
 * 宁可不说，也不替外部猜。
 *
 * 顺序即优先级。碰撞与到达是事件，第一时间说；饿与累是状态，要成立够久
 * 才说；走最不紧急，排最后。
 */
enum mem_lex_token {
    MEM_LEX_BLOCKED = 0, /* 挡：身体这一步又挨了一下 */
    MEM_LEX_ARRIVED,     /* 到：外部报了到达，且位姿可信 */
    MEM_LEX_HUNGRY,      /* 饿：energy 掉到线下 */
    MEM_LEX_TIRED,       /* 累：fatigue 高位，或身上剩的力气不足 */
    MEM_LEX_MOVING,      /* 走：外部报的位移确实在发生 */
    MEM_LEX_COUNT
};

/*
 * 外部能告诉核的三件事，其余的核自己知道。
 * posed 为 0 时 speed 与 arrived 一律不采信：没有位姿，位移与到达就是别人的
 * 说法，而词元必须说核自己能证实的事。
 */
struct mem_lex_world {
    mem_fx speed;   /* 0..1，按位姿算出来的位移强度 */
    mem_u32 posed;  /* 1 = 这一拍有位姿 */
    mem_u32 arrived;/* 1 = 这一拍发生了到达 */
    mem_u32 hit;    /* 1 = 外部报了这一拍发生碰撞 */
};

struct mem_lex {
    mem_u32 steps;
    mem_u32 said;                 /* 累计发声次数 */
    mem_u32 hold[MEM_LEX_COUNT];  /* 各词连续成立步数 */
    mem_u32 quiet[MEM_LEX_COUNT]; /* 各词连续不成立步数 */
    mem_u32 last_hits;            /* 已经认过的碰撞次数 */
    mem_u32 pend_hits;            /* 待认的碰撞次数 */
    mem_u32 gap;                  /* 状态词还欠的沉默步数 */
    mem_u8 level[MEM_LEX_COUNT];  /* 当前档位，0 = 不成立 */
    mem_u8 spoken[MEM_LEX_COUNT]; /* 状态词：说时的档位；事件词：1 = 已说 */
    mem_u8 pend;                  /* 位图：已锁存、还没说出去的事件 */
    mem_u8 cue;                   /* 上一次发出的词元 */
};

#define MEM_LEX_NONE 0xFFu

/* 饿：energy 每掉一档，可以再说一次。 */
#define MEM_LEX_HUNGRY_1 ((mem_fx)19661) /* 0.30 */
#define MEM_LEX_HUNGRY_2 ((mem_fx)13107) /* 0.20 */
#define MEM_LEX_HUNGRY_3 ((mem_fx)6554)  /* 0.10 */

/* 累：fatigue 抬高，或身上剩的力气相对上限跌下去。身体的苏醒水位是
 * 0.30，所以"力气不足"的线定在 0.20——两条线重合的话，每次力竭苏醒都
 * 会把这句话重新武装一遍，听起来像卡带。 */
#define MEM_LEX_TIRED_1 ((mem_fx)45875) /* 0.70 */
#define MEM_LEX_TIRED_2 ((mem_fx)55706) /* 0.85 */
#define MEM_LEX_TIRED_3 ((mem_fx)62259) /* 0.95 */
#define MEM_LEX_LOW_1 ((mem_fx)13107)   /* 0.20 */

#define MEM_LEX_MOVE_1 ((mem_fx)19661) /* 0.30 */
#define MEM_LEX_MOVE_2 ((mem_fx)39322) /* 0.60 */
#define MEM_LEX_MOVE_3 ((mem_fx)58982) /* 0.90 */

#define MEM_LEX_HOLD 15u /* 状态词要连续成立 1.5 s 才准说 */
#define MEM_LEX_QUIET 15u /* 也要连续 1.5 s 不成立，才允许下次重说 */
#define MEM_LEX_GAP 40u  /* 状态词之间至少 4 s 沉默；事件词不受此限 */

void mem_lex_init(void);

/* 便利入口：读最近一次报告与当前身体。 */
int mem_lex_step(const struct mem_lex_world *w);

/* 显式入口，测试用；行为与上面完全一致，只是状态由调用方给。 */
int mem_lex_step_at(const struct mem_report *rep, const struct mem_body *body,
                    const struct mem_lex_world *w);

/* 一个词真的发出去了：付沉默，记账。 */
void mem_lex_confirm(unsigned int token);

const struct mem_lex *mem_lex_get(void);
mem_u8 mem_lex_level(unsigned int token);       /* 0 = 不成立 */
const char *mem_lex_name(unsigned int token);   /* "hungry", "blocked", ... */

#endif
