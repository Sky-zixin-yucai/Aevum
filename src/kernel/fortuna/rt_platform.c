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
#define FRAME_PATH_COUNT 13u

#ifndef RT_BG_TASKS
#define RT_BG_TASKS 0
#endif

static u32 g_rt_latency[RT_LOOP_DEFAULT_CYCLES];
static volatile u64 g_tick_stamp_us;
static u8 g_control_active;
static u32 g_frame_div;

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

static void control_accept_input(void)
{
    struct uart_command cmd;

    while (uart_poll_command(&cmd)) {
        if (cmd.type == UART_CMD_PATH) {
            if (path_start((int)cmd.kind, cmd.values, 8) == 0)
                continue;
            /* 一旦宿主发过有效路径，就不再自动跑自检 LINE，控制权归宿主。 */
            g_control_active = 1u;
            g_frame_div = 0u;
        }
    }
}

/*
 * 0x05 路径状态帧按 3 个控制周期发一次（约 33 Hz）。
 * 字段顺序与 bridge 的 PATH_FIELDS 一一对应。
 */
static void control_send_status(void)
{
    struct path_status st;
    s32 v[13];

    if (g_control_active == 0u)
        return;
    if (++g_frame_div < 3u)
        return;
    g_frame_div = 0u;

    path_status_get(&st);
    v[0] = st.tick;
    v[1] = (s32)st.kind;
    v[2] = (s32)st.state;
    v[3] = (s32)st.fault;
    v[4] = st.s;
    v[5] = st.t;
    v[6] = st.x;
    v[7] = st.z;
    v[8] = st.dx;
    v[9] = st.dz;
    v[10] = st.kappa;
    v[11] = st.speed;
    v[12] = st.length;
    uart_path_frame(v, FRAME_PATH_COUNT);
}

void rt_platform_work(void)
{
    struct path_status status;

    control_accept_input();
    if (g_control_active == 0u) {
        path_status_get(&status);
        if (status.state != PATH_STATE_RUN) {
            struct path_line_params line = {
                0, 0, FXONE * 3 / 10, 0, FXONE / 10, 0, 1000
            };

            (void)path_line_start(&line);
        }
    }
    path_step();
    control_send_status();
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

    /* 跑分结束后继续做 100 Hz 控制任务，直到收到宿主的 P 命令。 */
    for (;;) {
        thread_sleep(1u);
        rt_platform_work();
    }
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

