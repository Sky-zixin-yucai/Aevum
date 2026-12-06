#ifndef AEVUM_COMMON_MEMORIA_MEM_NPC_H
#define AEVUM_COMMON_MEMORIA_MEM_NPC_H

#include "mem_types.h"
#include "memoria.h"

/*
 * Behaviour on top of the drives.
 *
 * The point of the cognitive core is that the kernel already owns the truth a
 * trainer would otherwise have to teach: tick, link, queue depth, packet rate.
 * So the layer that consumes it does not need to be learned either.  What sits
 * here is the part of an animal that is not cortex: a handful of fixed circuits
 * (rest when exhausted, flinch when threatened) plus a slow "which of these am
 * I doing" selector whose thresholds the drives move around.
 *
 * Two rules keep it honest:
 *   - the selector scores all moods every step and picks the best one, so the
 *     drives modulate behaviour continuously instead of setting flags.  The
 *     scores read a smoothed copy of the drives (0.8 s), because a mood is a
 *     stance, not a twitch: a single noisy sample should not change it;
 *   - a mood must survive MEM_NPC_MIN_DWELL steps before it can be replaced,
 *     and the incumbent gets a bonus, so noise does not produce flapping.  The
 *     fixed circuits bypass both, because a reflex that waits is not a reflex.
 *
 * Output is an intent, never an actuator command: a mood, a verb, and how
 * decided the choice was.
 */
enum mem_npc_mood {
    MEM_NPC_REST = 0,   /* exhausted: shut down, stop sampling */
    MEM_NPC_IDLE,       /* nothing worth doing */
    MEM_NPC_SCAN,       /* bored: look around, attend to change */
    MEM_NPC_SEEK,       /* curious: approach the new thing */
    MEM_NPC_WORK,       /* focused: stay on the current task */
    MEM_NPC_AVOID,      /* threatened: withdraw */
    MEM_NPC_COUNT
};

struct mem_npc {
    mem_u8 mood;             /* current mood, MEM_NPC_* */
    mem_u8 reflex;           /* 1 if a fixed circuit chose it, 0 if scored */
    mem_u32 dwell;           /* steps the current mood has held */
    mem_fx seen[MEM_DRIVES]; /* smoothed drives the selector actually reads */
    mem_u32 turns;           /* mood changes since init */
    mem_fx urgency;          /* winner margin over the runner up, 0..1 */
    mem_fx score[MEM_NPC_COUNT];
    mem_fx gain;             /* attention gain the caller should apply, 0.85..1.15 */
};

void mem_npc_init(void);

/* Feed one drive vector; returns the new state (same pointer as mem_npc_get). */
const struct mem_npc *mem_npc_step(const mem_fx drives[MEM_DRIVES]);
const struct mem_npc *mem_npc_get(void);

const char *mem_npc_mood_name(unsigned int mood);   /* "rest", "scan", ... */
const char *mem_npc_verb(unsigned int mood);        /* "rest", "look", ... */

/*
 * 奖励结算：把这一拍的奖励记到上一拍选中的心情上。动作之后奖励才到，
 * 所以结算的是"已经发生的那次选择"，不是这一拍还没做的选择。
 */
void mem_npc_credit(mem_fx level);
mem_u32 mem_npc_credit_steps(void);

/* 6×8 个评分权重，Q16.16，行优先。给落盘和诊断用。 */
mem_i32 *mem_npc_w(void);

#endif
