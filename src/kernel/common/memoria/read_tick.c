#include "read_tick.h"

void mem_tick_init(struct mem_tick *t, mem_u32 hz, mem_u32 catchup)
{
    if (hz == 0)
        hz = 1;
    if (catchup == 0)
        catchup = 1;

    t->start_us = 0;
    t->period_us = 1000000u / hz;
    if (t->period_us == 0)
        t->period_us = 1;
    t->steps = 0;
    t->skipped_us = 0;
    t->lag_sum_us = 0;
    t->catchup = catchup;
    t->overruns = 0;
    t->max_due = 0;
    t->max_lag_us = 0;
    t->samples = 0;
    t->regress = 0;
    t->primed = 0;
}

mem_u32 mem_tick_sync(struct mem_tick *t, mem_u64 now_us)
{
    mem_u64 elapsed;
    mem_u64 usable;
    mem_u64 ideal;
    mem_u64 due;
    mem_u64 lag;

    t->samples++;

    /* 第一次只对表：从这一拍开始算时间，不补历史。 */
    if (!t->primed) {
        t->start_us = now_us;
        t->primed = 1;
        return 0;
    }

    if (now_us < t->start_us) {
        t->regress++;
        return 0;
    }

    elapsed = now_us - t->start_us;
    if (elapsed <= t->skipped_us)
        return 0;

    /* 被丢掉的时间永久退出：真实经过的时间减去它，才是核该经历的时间。 */
    usable = elapsed - t->skipped_us;
    ideal = usable / t->period_us;
    if (ideal <= t->steps)
        return 0;

    due = ideal - t->steps;
    if (due > (mem_u64)t->catchup) {
        /* 超出的部分不补，记账走人。 */
        t->skipped_us += (due - t->catchup) * t->period_us;
        t->overruns++;
        due = t->catchup;
    }

    t->steps += due;

    if (due > t->max_due)
        t->max_due = (mem_u32)due;

    lag = elapsed - t->skipped_us - t->steps * t->period_us;
    t->lag_sum_us += lag;
    if (lag > t->max_lag_us)
        t->max_lag_us = (mem_u32)lag;

    return (mem_u32)due;
}

mem_u64 mem_tick_lag_us(const struct mem_tick *t, mem_u64 now_us)
{
    mem_u64 elapsed;

    if (!t->primed || now_us < t->start_us)
        return 0;
    elapsed = now_us - t->start_us;
    if (elapsed <= t->skipped_us)
        return 0;
    elapsed -= t->skipped_us;
    if (elapsed <= t->steps * t->period_us)
        return 0;
    return elapsed - t->steps * t->period_us;
}
