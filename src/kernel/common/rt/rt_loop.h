#ifndef AEVUM_COMMON_RT_LOOP_H
#define AEVUM_COMMON_RT_LOOP_H

/*
 * 三内核共用的 100 Hz 控制环跑分夹具。
 *
 * 契约与 tests/kernel/rt/README.md 对齐：周期 P=10 ms、执行预算 Q=2 ms、
 * 截止期 D=10 ms。这里只负责“按 tick 释放、量唤醒延迟、量执行时间、
 * 汇总 p50/p99/最大值”，时间源、睡眠和实际控制工作由各内核提供。
 *
 * 平台钩子：
 *   rt_platform_sleep_period()  阻塞到下一个 100 Hz tick；
 *   rt_platform_tick_count()    已发生的 tick 序号；
 *   rt_platform_tick_time_us()  最近一次 tick 中断到达时的单调微秒时间；
 *   rt_platform_now_us()        单调微秒时钟；
 *   rt_platform_work()          一拍控制工作（几何 path_step 等）。
 */

typedef unsigned int rt_u32;
typedef unsigned long long rt_u64;
typedef long long rt_s64;

#define RT_LOOP_DEFAULT_CYCLES 1000u
#define RT_LOOP_SAMPLE_MAX     1024u

typedef struct {
    rt_u32 cycles;
    rt_u32 period_us;
    rt_u32 max_latency_us;
    rt_u32 p50_latency_us;
    rt_u32 p99_latency_us;
    rt_u32 max_jitter_us;
    rt_u32 max_exec_us;
    rt_u32 miss;
    rt_u32 overrun;
} rt_loop_result_t;

/*
 * latency_buf 至少 capacity 项；cycles 不能超过 capacity 和
 * RT_LOOP_SAMPLE_MAX。结果里的 p50/p99 会就地排序 latency_buf。
 */
void rt_loop_run(rt_u32 cycles, rt_u32 period_us, rt_u32 *latency_buf,
                 rt_u32 capacity, rt_loop_result_t *out);

#endif
