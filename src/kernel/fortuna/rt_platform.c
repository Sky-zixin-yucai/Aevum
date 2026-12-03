#include "rt_platform.h"

#include "drivers/uart.h"
#include "fixed.h"
#include "path.h"
#include "rt_loop.h"
#include "sched.h"
#include "types.h"

#define RT_CONTROL_PRIORITY FORTUNA_RT_PRIORITY
#define RT_PERIOD_US 10000u
#define RT_QEMU_TIMEBASE_HZ 10000000u

#ifndef RT_BG_TASKS
#define RT_BG_TASKS 0
#endif

static u32 g_rt_latency[RT_LOOP_DEFAULT_CYCLES];
static volatile u64 g_tick_stamp_us;

static u64 rdtime64(void)
{
    u32 hi;
    u32 lo;

    /* RV32 的 rdtime 只写低 32 位，高 32 位必须从 timeh 读。 */
    __asm__ volatile("rdtime %0" : "=r"(lo));
    __asm__ volatile("rdtimeh %0" : "=r"(hi));
    return ((u64)hi << 32) | (u64)lo;
}

rt_u64 rt_platform_now_us(void)
{
    return rdtime64() / (RT_QEMU_TIMEBASE_HZ / 1000000u);
}

rt_u32 rt_platform_tick_count(void)
{
    return sched_ticks();
}

rt_u64 rt_platform_tick_time_us(void)
{
    return g_tick_stamp_us;
}

void rt_platform_tick_stamp(void)
{
    g_tick_stamp_us = rdtime64() / (RT_QEMU_TIMEBASE_HZ / 1000000u);
}

void rt_platform_sleep_period(void)
{
    thread_sleep(1u);
}

void rt_platform_work(void)
{
    struct path_status status;

    path_status_get(&status);
    if (status.state != PATH_STATE_RUN) {
        struct path_line_params line = {
            0, 0, FXONE * 3 / 10, 0, FXONE / 10, 0, 1000
        };

        (void)path_line_start(&line);
    }
    path_step();
}

static void rt_control_thread(void *arg)
{
    rt_loop_result_t result;
    u32 start_tick;
    u32 span_ticks;

    (void)arg;
    uart_puts("rt control: start\n");
    start_tick = sched_ticks();
    rt_loop_run(RT_LOOP_DEFAULT_CYCLES, RT_PERIOD_US, g_rt_latency,
                RT_LOOP_DEFAULT_CYCLES, &result);
    span_ticks = sched_ticks() - start_tick;

    uart_puts("rt control: max=");
    uart_put_u32(result.max_latency_us);
    uart_puts("us p50=");
    uart_put_u32(result.p50_latency_us);
    uart_puts("us p99=");
    uart_put_u32(result.p99_latency_us);
    uart_puts("us jitter=");
    uart_put_u32(result.max_jitter_us);
    uart_puts("us exec=");
    uart_put_u32(result.max_exec_us);
    uart_puts("us miss=");
    uart_put_u32(result.miss);
    uart_puts(" overrun=");
    uart_put_u32(result.overrun);
    uart_puts(" span=");
    uart_put_u32(span_ticks);
    uart_puts(" ticks\n");

    for (;;)
        thread_sleep(100u);
}

static void rt_bg_thread(void *arg)
{
    volatile u32 state = (u32)arg + 1u;
    u32 i;

    for (;;) {
        for (i = 0; i < 1024u; i++)
            state = state * 1664525u + 1013904223u;
        __asm__ volatile("" : : "r"(state) : "memory");
    }
}

void rt_control_start(void)
{
    struct thread *t = thread_create(rt_control_thread, 0, RT_CONTROL_PRIORITY);
    u32 i;

    uart_puts("rt control: create ");
    uart_put_u32(t != 0 ? 1u : 0u);
    uart_puts("\n");

    for (i = 0; i < RT_BG_TASKS; i++) {
        struct thread *bg = thread_create(rt_bg_thread, (void *)(u32)i, 1);

        if (bg == 0)
            break;
    }
    uart_puts("rt bg: ");
    uart_put_u32(i);
    uart_puts("\n");
}

