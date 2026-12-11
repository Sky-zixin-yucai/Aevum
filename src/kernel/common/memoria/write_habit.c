#include "write_habit.h"

/*
 * 一个槽的一生很短：进来时满敏感，被反复喂就往下掉，不喂就慢慢回来。全部
 * 用 mem_mul 做逼近，不用算术右移——对负数做右移在不同编译器上语义不一，
 * 而这个模块要能原样编进 rv32 与宿主两处。
 */

static struct mem_habit habit;

void mem_habit_init(void)
{
    unsigned int i;

    for (i = 0; i < MEM_STIM; i++) {
        habit.slot[i].id = 0;
        habit.slot[i].h = MEM_FX_ONE;
        habit.slot[i].floor = MEM_HABIT_FLOOR;
        habit.slot[i].last = 0;
    }
    habit.steps = 0;
    habit.hits = 0;
    habit.evicted = 0;
}

const struct mem_habit *mem_habit_get(void)
{
    return &habit;
}

/*
 * 向目标逼近一步。target 在 h 上面就是升，在下面就是降；差值是负的时候
 * mem_mul 会带符号算，所以这一条路径同时覆盖暴露、恢复和地板衰减，不必写
 * 三份。
 */
static mem_fx move_to(mem_fx h, mem_fx target, mem_fx rate)
{
    return mem_add(h, mem_mul(mem_sub(target, h), rate));
}

static void stim_hit(struct mem_stim *s, mem_fx impact)
{
    mem_fx rise = mem_mul(impact, MEM_HABIT_HIT_RISE);
    mem_fx raise = mem_mul(impact, MEM_HABIT_HIT_FLOOR);

    s->h = mem_add(s->h, rise);
    if (s->h > MEM_FX_ONE)
        s->h = MEM_FX_ONE;
    s->floor = mem_add(s->floor, raise);
    if (s->floor > MEM_FX_ONE)
        s->floor = MEM_FX_ONE;
}

static int stim_present(const struct mem_stim *s, const mem_u32 *ids, mem_u32 n)
{
    mem_u32 k;

    for (k = 0; k < n; k++)
        if (ids[k] == s->id)
            return 1;
    return 0;
}

static struct mem_stim *find_slot(mem_u32 id)
{
    unsigned int i;

    for (i = 0; i < MEM_STIM; i++)
        if (habit.slot[i].id == id)
            return &habit.slot[i];
    return 0;
}

/*
 * 挑一个槽给新来者：空的优先，否则挤掉最久没出现的那个。常驻的东西说明它
 * 还在这世界里，不该因为来了个新的就被抹掉。
 */
static struct mem_stim *take_slot(void)
{
    unsigned int i;
    struct mem_stim *worst = &habit.slot[0];

    for (i = 0; i < MEM_STIM; i++)
        if (habit.slot[i].id == 0)
            return &habit.slot[i];

    for (i = 1; i < MEM_STIM; i++) {
        if (habit.slot[i].last < worst->last)
            worst = &habit.slot[i];
    }
    habit.evicted++;
    return worst;
}

const struct mem_habit *mem_habit_step(const mem_u32 *ids, mem_u32 n,
                                       mem_fx impact)
{
    unsigned int i;
    mem_u32 k;

    if (impact < 0)
        impact = 0;
    if (impact > MEM_FX_ONE)
        impact = MEM_FX_ONE;

    habit.steps++;

    /* 1. 老槽先结算：在场的往下逼，不在场的往回来。 */
    for (i = 0; i < MEM_STIM; i++) {
        struct mem_stim *s = &habit.slot[i];

        if (s->id == 0)
            continue;
        if (stim_present(s, ids, n)) {
            s->last = habit.steps;
            s->h = move_to(s->h, s->floor, MEM_HABIT_EXPOSE_RATE);
            if (impact > 0)
                stim_hit(s, impact);
        } else {
            s->h = move_to(s->h, MEM_FX_ONE, MEM_HABIT_RECOVER_RATE);
            /* 疤会淡，只是很慢：七分钟量级，比恢复慢一个数量级之上。 */
            s->floor = move_to(s->floor, 0, MEM_HABIT_FLOOR_DECAY);
        }
    }

    /* 2. 新面孔入场，从满敏感开始。 */
    for (k = 0; k < n; k++) {
        struct mem_stim *s;

        if (ids[k] == 0 || find_slot(ids[k]) != 0)
            continue;
        s = take_slot();
        s->id = ids[k];
        s->h = MEM_FX_ONE;
        s->floor = MEM_HABIT_FLOOR;
        s->last = habit.steps;
        if (impact > 0)
            stim_hit(s, impact);
    }

    if (impact > 0)
        habit.hits++;

    return &habit;
}

mem_fx mem_habit_gain(mem_u32 id)
{
    struct mem_stim *s = find_slot(id);

    return s != 0 ? s->h : MEM_FX_ONE;
}

mem_u32 mem_habit_slots(void)
{
    unsigned int i;
    mem_u32 used = 0;

    for (i = 0; i < MEM_STIM; i++)
        if (habit.slot[i].id != 0)
            used++;
    return used;
}
