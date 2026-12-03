#include "config.h"
#include "path.h"
#include "rt_loop.h"
#include "task.h"
#include "timebase.h"

static volatile rt_u64 g_tick_stamp_us;

rt_u64 rt_platform_now_us(void)
{
    return (rt_u64)(timebase_ticks() / (CONFIG_SYSTIMER_HZ / 1000000u));
}

rt_u64 rt_platform_tick_time_us(void)
{
    return g_tick_stamp_us;
}

void rt_platform_tick_stamp(void)
{
    g_tick_stamp_us = rt_platform_now_us();
}

rt_u32 rt_platform_tick_count(void)
{
    return sched_ticks();
}

void rt_platform_sleep_period(void)
{
    int current = sched_current();

    if (current >= 0) {
        (void)task_sleep((task_id_t)current, 1u);
        (void)task_yield();
    } else {
        (void)task_yield();
    }
}

void rt_platform_work(void)
{
    path_step();
}
