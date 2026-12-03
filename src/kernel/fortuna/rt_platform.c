#include "rt_platform.h"

#include "drivers/uart.h"
#include "net/bt.h"
#include "fixed.h"
#include "goal.h"
#include "joint.h"
#include "motion.h"
#include "net/net.h"
#include "net/wan.h"
#include "path.h"
#include "rt_loop.h"
#include "sched.h"
#include "status.h"
#include "types.h"

#define RT_CONTROL_PRIORITY FORTUNA_RT_PRIORITY
#define RT_PERIOD_US 10000u
#define RT_QEMU_TIMEBASE_HZ 10000000u
#define FRAME_PATH_COUNT 13u
#define FRAME_GOAL_DIV 3u

#ifndef RT_BG_TASKS
#define RT_BG_TASKS 0
#endif

static u32 g_rt_latency[RT_LOOP_DEFAULT_CYCLES];
static volatile u64 g_tick_stamp_us;
static u32 g_frame_div;
static u32 g_peer_ip;
static u16 g_peer_port;
static u8 g_peer_valid;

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

static void control_reply(const struct goal *goal, unsigned char state,
                          unsigned char fault)
{
    struct goal_status st;
    unsigned char frame[32];
    geom_u32 len = 0;

    if (!g_peer_valid)
        return;

    st.id = goal->id;
    st.state = state;
    st.kind = goal->kind;
    st.fault = fault;
    st.reserved = 0;
    st.tick = 0;
    if (goal_status_encode(&st, frame, sizeof(frame), &len) != 0)
        return;
    (void)net_udp_send(g_peer_ip, g_peer_port, NET_CONTROL_PORT, frame, len);
}

static void control_accept_goal(void)
{
    unsigned char packet[GOAL_MAX_WIRE];
    geom_u32 len;
    u32 src_ip;
    u16 src_port;

    while (net_udp_recv(packet, sizeof(packet), &len, &src_ip, &src_port)) {
        struct goal goal;

        if (goal_decode(packet, len, &goal) != 0) {
            uart_puts("goal: bad frame\n");
            continue;
        }

        g_peer_ip = src_ip;
        g_peer_port = src_port;
        g_peer_valid = 1;

        if (motion_submit(&goal) == 0) {
            uart_puts("goal: accepted id=");
            uart_put_u32(goal.id);
            uart_puts(" kind=");
            uart_put_u32(goal.kind);
            uart_puts("\n");
            control_reply(&goal, GOAL_STATE_ACCEPTED, GOAL_FAULT_NONE);
        } else {
            uart_puts("goal: rejected id=");
            uart_put_u32(goal.id);
            uart_puts(" kind=");
            uart_put_u32(goal.kind);
            uart_puts("\n");
            control_reply(&goal, GOAL_STATE_REJECTED, GOAL_FAULT_BAD_PARAM);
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
    struct motion_status ms;
    struct goal_status gs;
    unsigned char path_frame[STATUS_FRAME_MAX];
    unsigned char goal_frame[32];
    geom_u32 path_len = 0;
    geom_u32 goal_len = 0;
    s32 v[13];

    if (!g_peer_valid)
        return;
    if (++g_frame_div < FRAME_GOAL_DIV)
        return;
    g_frame_div = 0;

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
    if (status_path_encode(v, FRAME_PATH_COUNT, path_frame, sizeof(path_frame),
                           &path_len) == 0) {
        (void)net_udp_send(g_peer_ip, g_peer_port, NET_CONTROL_PORT,
                           path_frame, path_len);
    }

    motion_status_get(&ms);
    gs.id = ms.goal_id;
    gs.state = ms.state;
    gs.kind = ms.kind;
    gs.fault = ms.fault;
    gs.reserved = 0;
    gs.tick = ms.tick;
    if (goal_status_encode(&gs, goal_frame, sizeof(goal_frame), &goal_len) == 0) {
        (void)net_udp_send(g_peer_ip, g_peer_port, NET_CONTROL_PORT,
                           goal_frame, goal_len);
    }
}

void rt_platform_work(void)
{
    net_poll();
    wan_poll();
    bt_poll();
    control_accept_goal();
    motion_tick();
    joint_tick();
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

    /* 跑分结束后继续做 100 Hz 控制任务，网络目标由 rt_platform_work 收取。 */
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
    struct thread *t;
    u32 i;

    motion_init();
    joint_init();
    wan_init();
    bt_init();
    t = thread_create(rt_control_thread, 0, RT_CONTROL_PRIORITY);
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

