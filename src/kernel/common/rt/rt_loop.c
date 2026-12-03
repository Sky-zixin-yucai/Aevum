#include "rt_loop.h"

/* 由各内核实现，禁止在公共层假设定时器频率或线程 API。 */
rt_u64 rt_platform_now_us(void);
rt_u32 rt_platform_tick_count(void);
rt_u64 rt_platform_tick_time_us(void);
void rt_platform_sleep_period(void);
void rt_platform_work(void);

static rt_u32 abs_diff(rt_u32 a, rt_u32 b)
{
    return a > b ? a - b : b - a;
}

static void sort_u32(rt_u32 *values, rt_u32 n)
{
    rt_u32 i;

    /* 样本最多 1024 项，插入排序比引入 qsort 更省 freestanding 依赖。 */
    for (i = 1; i < n; i++) {
        rt_u32 value = values[i];
        rt_u32 j = i;

        while (j > 0 && values[j - 1] > value) {
            values[j] = values[j - 1];
            j--;
        }
        values[j] = value;
    }
}

void rt_loop_run(rt_u32 cycles, rt_u32 period_us, rt_u32 *latency_buf,
                 rt_u32 capacity, rt_loop_result_t *out)
{
    rt_u32 i;
    rt_u32 prev_latency = 0;

    if (out == 0)
        return;
    out->cycles = 0;
    out->period_us = period_us;
    out->max_latency_us = 0;
    out->p50_latency_us = 0;
    out->p99_latency_us = 0;
    out->max_jitter_us = 0;
    out->max_exec_us = 0;
    out->miss = 0;
    out->overrun = 0;

    if (latency_buf == 0 || capacity == 0)
        return;
    if (cycles > capacity)
        cycles = capacity;
    if (cycles > RT_LOOP_SAMPLE_MAX)
        cycles = RT_LOOP_SAMPLE_MAX;

    for (i = 0; i < cycles; i++) {
        rt_u64 release;
        rt_u64 start;
        rt_u64 end;
        rt_s64 latency;
        rt_u32 lat;
        rt_u32 exec;
        rt_u32 jitter;

        rt_platform_sleep_period();

        release = rt_platform_tick_time_us();
        start = rt_platform_now_us();
        latency = (rt_s64)start - (rt_s64)release;

        /* tick 序号来自调度器，正常情况下 start 不会早于 release。 */
        lat = latency > 0 ? (rt_u32)latency : 0u;

        rt_platform_work();
        end = rt_platform_now_us();
        exec = (rt_u32)(end - start);

        latency_buf[i] = lat;
        if (lat > out->max_latency_us)
            out->max_latency_us = lat;
        if (exec > out->max_exec_us)
            out->max_exec_us = exec;
        if (i > 0) {
            jitter = abs_diff(lat, prev_latency);
            if (jitter > out->max_jitter_us)
                out->max_jitter_us = jitter;
        }
        if (lat > period_us)
            out->miss++;
        if (exec > period_us / 5u)
            out->overrun++;
        prev_latency = lat;
    }

    out->cycles = cycles;
    sort_u32(latency_buf, cycles);
    out->p50_latency_us = latency_buf[cycles / 2u];
    out->p99_latency_us = latency_buf[(cycles * 99u) / 100u];
}
