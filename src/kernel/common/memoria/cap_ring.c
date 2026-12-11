#include "cap_ring.h"

#include "ring.h"
#include "apply_act.h"

/*
 * 容量的统一口。四个数来自两个核各自的读数，成长与回收各只有一个实现：
 *   - 成长：记忆核 mem_grow_unit，动作核 act_grow_to（各 +1 格）
 *   - 加宽：记忆核 mem_widen_hidden，动作核 act_set_units（各 ×2）
 *   - 回收：记忆核 mem_forget_once，动作核 act_recycle_now
 * 没有"先长哪边"的选择，也没有开关：一次调用就是两边同时。
 */

void mem_cap_get(struct mem_cap *c)
{
    if (c == 0)
        return;
    c->units = mem_units();
    c->width = mem_hid();
    c->experts = act_experts();
    c->basis = act_units();
}

mem_u32 mem_cap_grow(void)
{
    mem_u32 n = 0;
    mem_u32 e;

    if (mem_grow_unit() != -1)
        n++;

    /*
     * 专家表没有编译期上界（按需翻倍，唯一的止境是内存），所以先用
     * act_grow_to 长一格，再读回来核对；没长成就不算。
     */
    e = act_experts();
    act_grow_to(e + 1u);
    if (act_experts() > e)
        n++;

    return n;
}

mem_u32 mem_cap_widen(void)
{
    int w = mem_widen_hidden();
    mem_u32 b;

    if (w == -1)
        return 0;

    /*
     * 记忆核加宽成了，动作核的基也翻一倍：同一个宽度刻度，两边同时。
     * 基还是 0（动作核没启用基）时，加宽等于把它建到 2——"一倍"是从一个基算起。
     */
    b = act_units();
    if (b > (mem_u32)0x7fffffffu)
        return (mem_u32)w;
    act_set_units(b == 0u ? 2u : b * 2u);

    return (mem_u32)w;
}

void mem_cap_recycle(void)
{
    mem_forget_once();
    act_recycle_now();
}
