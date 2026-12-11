#include "write_hub.h"

#include "apply_act.h"
#include "lang.h"
#include "score_mood.h"

/*
 * 三处结账的合体。这个文件自己不做算术——算术在各自核里，规则不改；
 * 这里只负责"一次请求，按范围分发到所有该收的人"。
 *
 * 记忆核（memoria）没有对外的 credit 入口：它的 Hebbian 在 mem_step 内部
 * 按 novelty 与驱动自己更新，所以这里只置一个标记，下一拍核可以读。
 */

static mem_u32 g_mem_flag;

void mem_learn_apply(const struct mem_learn_req *req)
{
    mem_u32 scope;

    if (req == 0)
        return;
    scope = req->scope != 0 ? req->scope : MEM_LEARN_ALL;
    if ((scope & MEM_LEARN_ACT) != 0)
        act_credit(req->value);
    if ((scope & MEM_LEARN_MOOD) != 0)
        mem_npc_credit(req->value);
    if ((scope & MEM_LEARN_MEM) != 0)
        g_mem_flag = 1u;
    if ((scope & MEM_LEARN_LANG) != 0 && req->ctx != 0 &&
        req->tgt != (unsigned int)-1 && req->tgt < (unsigned int)BP_VOCAB)
        bp_train(req->ctx, req->tgt);
}

mem_u32 mem_learn_mem_flag(void) { return g_mem_flag; }

void mem_learn_reset(void) { g_mem_flag = 0u; }
