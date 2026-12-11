#include "diff_result.h"

#include "apply_act.h"
#include "base_learn.h"

static void ring_learn(mem_fx v, mem_u32 scope)
{
    struct mem_learn_req r;

    r.value = v;
    r.scope = scope;
    r.ctx = 0;
    r.tgt = (unsigned int)-1;
    mem_learn_apply(&r);
}

void ring_result(const struct ring_now *now, const struct ring_prev *prev,
                 struct ring_result *res)
{
    res->arrived = (now->arrived != 0u && prev->was_arrived == 0u) ? 1u : 0u;
    res->rested = (now->rest != 0u && prev->was_rest == 0u) ? 1u : 0u;
    res->hit = (now->touch != 0u && prev->touch == 0u) ? 1u : 0u;
    res->touching = now->touch;
}

void ring_ledger(const struct ring_result *res, mem_u32 act_on,
                 mem_u32 has_lang, struct ring_ledger *led)
{
    led->rewards = 0;
    led->pulse = 0;
    led->hits = 0;
    led->lang = has_lang != 0u ? 1u : 0u;

    if (res->arrived != 0u) {
        led->rewards++;
        led->pulse = mem_lr.ring_pulse;
        if (act_on) {
            ring_learn((mem_fx)mem_lr.ring_rwd_gain, MEM_LEARN_ACT); /* 0.25 */
            /* 到点是"成"，动作头记这一次结果。 */
            act_note_outcome(1u);
        }
    }

    if (res->rested != 0u) {
        led->rewards++;
        led->pulse = mem_lr.ring_pulse;
        if (act_on)
            ring_learn((mem_fx)mem_lr.ring_rwd_gain, MEM_LEARN_ACT); /* 0.25 */
    }

    if (res->hit != 0u) {
        led->hits++;
        if (act_on) {
            ring_learn(-(mem_fx)mem_lr.ring_hit_gain, MEM_LEARN_ACT); /* 写 -1，由 act.c 封顶裁到 -0.25 */
            act_episode_end();
            act_note_outcome(0u);
        }
    }
}
