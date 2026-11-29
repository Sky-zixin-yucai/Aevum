#ifdef AEVUM_RT_BENCH

#include "app/rtbench/rtbench.h"
#include "arch/x86/interrupt.h"
#include "arch/x86/lapic.h"
#include "arch/x86/tsc.h"
#include "config/memory.h"
#include "drivers/serial/uart.h"
#include "kernel/proc.h"
#include "kernel/task.h"
#include "kernel/task/stack.h"
#include "kernel/rt_mutex.h"
#include "kernel/mm/address_space.h"
#include "lib/format.h"

extern u8 user_program_start[];
extern u8 user_program_end[];

#ifndef RT_BG_TASKS
#define RT_BG_TASKS 0
#endif

#ifndef RT_WORK_US
#define RT_WORK_US 1800u
#endif

#ifndef RT_BUDGET
#define RT_BUDGET 0
#endif

#ifndef RT_BUDGET_ONESHOT
#define RT_BUDGET_ONESHOT 1
#endif

#ifndef RT_QUEUE_TEST
#define RT_QUEUE_TEST 0
#endif

#ifndef RT_PI_TEST
#define RT_PI_TEST 0
#endif

/*
 * P13.6：0 无继承，1 等待者优先级继承，2 立即优先级天花板。
 * 保留 RT_PI_ENABLE 作为旧命令行兼容：0->mode 0，1->mode 1。
 */
#ifndef RT_PI_MODE
#ifdef RT_PI_ENABLE
#define RT_PI_MODE (RT_PI_ENABLE ? 1 : 0)
#else
#define RT_PI_MODE 1
#endif
#endif

#ifndef RT_PI_CEILING
#define RT_PI_CEILING 0
#endif

#ifndef RT_PI_CHAIN
#define RT_PI_CHAIN 0
#endif

#ifndef RT_PI_CHAIN_ENABLE
#define RT_PI_CHAIN_ENABLE 1
#endif

#ifndef RT_LOCK_STRESS
#define RT_LOCK_STRESS 0
#endif

#ifndef RT_LOCK_CONTEND
#define RT_LOCK_CONTEND 0
#endif

#ifndef RT_LOCK_CONTEND_PI
#define RT_LOCK_CONTEND_PI 1
#endif

#ifndef RT_LOCK_CONTEND_CEIL
#define RT_LOCK_CONTEND_CEIL RT_MUTEX_NO_CEILING
#endif

#ifndef RT_LOCK_CONTEND_ROUNDS
#define RT_LOCK_CONTEND_ROUNDS 1000
#endif

#ifndef RT_LOCK_PRIO
#define RT_LOCK_PRIO 0
#endif

#ifndef RT_LOCK_PRIO_ORDER
#define RT_LOCK_PRIO_ORDER 1
#endif

#ifndef RT_CHAIN_STRESS
#define RT_CHAIN_STRESS 0
#endif

#ifndef RT_CHAIN_STRESS_CHAIN
#define RT_CHAIN_STRESS_CHAIN 1
#endif

#ifndef RT_CHAIN_STRESS_ROUNDS
#define RT_CHAIN_STRESS_ROUNDS 1000
#endif

#if RT_CHAIN_STRESS_ROUNDS < 1
#error "RT_CHAIN_STRESS_ROUNDS must be >= 1"
#endif

#ifndef RT_CHAIN3
#define RT_CHAIN3 0
#endif

#ifndef RT_CHAIN3_CHAIN
#define RT_CHAIN3_CHAIN 1
#endif

#ifndef RT_CHAIN3_ROUNDS
#define RT_CHAIN3_ROUNDS 1000
#endif

#if RT_CHAIN3_ROUNDS < 1
#error "RT_CHAIN3_ROUNDS must be >= 1"
#endif

#ifndef RT_HOLD3
#define RT_HOLD3 0
#endif

#if RT_BG_TASKS > 12
#error "RT_BG_TASKS must be 0..12 (PROC_MAX=12)"
#endif

#define RT_MAX_BG        12
#define RT_PERIODS       1000u
#define RT_PERIOD_US     10000u
#define RT_BUDGET_US     2000u
#define RT_DEADLINE_US   10000u

static struct task_struct *rt_control_task;
static struct task_struct *rt_idle_task;
#if RT_QUEUE_TEST
static struct task_struct *rt_low_task;
static struct task_struct *rt_fifo_a_task;
static struct task_struct *rt_fifo_b_task;
static u32 rt_low_ticks;
static u32 rt_fifo_seq;
static u32 rt_fifo_a_ord;
static u32 rt_fifo_b_ord;
static u32 rt_fifo_ok;
#endif
#if RT_BG_TASKS > 0
static struct process *rt_bg[RT_MAX_BG];
#endif
#if RT_PI_TEST
static struct rt_mutex pi_mutex;
static struct task_struct *pi_low_task;
static struct task_struct *pi_med_task;
static volatile u32 pi_go;
static volatile u32 pi_low_locked;
static volatile u32 pi_med_stop;
static volatile u32 pi_med_ticks;
static volatile u32 pi_lock_p;
static u32 pi_wait_cycles;
static int pi_rc;
static u32 pi_locks;
static u32 pi_waits;
static u32 pi_boosts;
static u32 pi_restores;
#endif
static u16 rt_lat_us[RT_PERIODS];

static u32 cycles_per_us;
static u32 calib_ok;
static u32 lat_count;
static u32 lat_max_cycles;
static u32 jitter_max_cycles;
static u32 exec_max_cycles;
static u32 deadline_miss;
static u32 exec_wall_over;
static u32 cut_jobs;
static u32 post_cut_sum_us;
static u32 post_cut_max_cycles;
static u32 after_cut_sum_us;
static u32 after_cut_max_cycles;
static u32 wake_miss;
static u32 sleep_fail;
static u32 late_count;

static void out(const char *s)
{
    u32 n = 0;
    while (s[n]) n++;
    uart_write((const u8 *)s, n);
}

static void out_u32(u32 v)
{
    char buf[12];
    int n = fmt_dec(buf, v);
    uart_write((const u8 *)buf, (u32)n);
}

#if RT_LOCK_STRESS || RT_LOCK_CONTEND || RT_CHAIN3 || RT_HOLD3
static void out_i32(int v)
{
    if (v < 0) {
        out("-");
        out_u32((u32)(-v));
    } else {
        out_u32((u32)v);
    }
}
#endif

static void rt_idle(void)
{
    for (;;) {
        task_note_idle_hlt();
        __asm__ __volatile__("sti; hlt" ::: "memory");
    }
}

#if RT_QUEUE_TEST
/*
 * P13.1：优先级 1 的 RT 探针。它只在 priority 0 的控制任务睡眠时运行；
 * 如果高优先级 RT 没有抢占它，控制周期的 miss 会立刻暴露。
 */
static void rt_low(void)
{
    for (;;) {
        rt_low_ticks++;
        (void)task_sleep_ticks(1);
    }
}

/*
 * P13.1 FIFO 探针：两个同优先级 RT 任务按创建顺序入队。A 先记录序号并
 * 永久阻塞，B 再运行；如果链尾插入正确，A=1、B=2。两个任务只跑一次，
 * 不抢 rtlow 的 tick 计数。
 */
static void rt_fifo_a(void)
{
    rt_fifo_seq++;
    rt_fifo_a_ord = rt_fifo_seq;
    (void)task_block();
    for (;;) (void)task_sleep_ticks(1000);
}

static void rt_fifo_b(void)
{
    rt_fifo_seq++;
    rt_fifo_b_ord = rt_fifo_seq;
    (void)task_block();
    for (;;) (void)task_sleep_ticks(1000);
}
#endif

static u32 rt_period_ticks(void)
{
    u32 hz = interrupt_tick_hz();
    if (!hz) hz = 100u;
    return (RT_PERIOD_US * hz + 999999u) / 1000000u;
}

static void rt_calibrate(void)
{
    u32 hz = interrupt_tick_hz();
    u32 period_ticks = rt_period_ticks();
    u32 cal_ticks = period_ticks * 10u;
    u32 t0, t1, c0, c1, dt;

    if (!hz || !period_ticks) {
        cycles_per_us = 1u;
        calib_ok = 0u;
        return;
    }

    t0 = task_tick_total();
    c0 = tsc_read32();
    (void)task_sleep_ticks(cal_ticks);
    t1 = task_tick_total();
    c1 = tsc_read32();
    dt = t1 - t0;

    if (!dt) {
        cycles_per_us = 1u;
        calib_ok = 0u;
        return;
    }

    cycles_per_us = ((c1 - c0) / dt) / (1000000u / hz);
    if (!cycles_per_us) {
        cycles_per_us = 1u;
        calib_ok = 0u;
    } else {
        calib_ok = 1u;
    }
}

static void rt_work(u32 start, u32 work_cycles)
{
    u32 last = start;
    u32 ran = 0;
    u32 gap_limit = cycles_per_us ? cycles_per_us * 1000u : 0x100000u;

    do {
        u32 now = tsc_read32();
        u32 delta = now - last;

        /*
         * 硬截断会留下 8ms 级 throttle 空档；只累计正常的微秒级循环间隔，
         * 超过 1ms 的间隔当作挂起，不计入 CPU 工作量。这样 3ms 作业被
         * 2ms 截断后，恢复时还会补跑剩余 1ms，而不是被墙钟直接判完成。
         */
        if (delta <= gap_limit) ran += delta;
        last = now;
    } while (ran < work_cycles);
}

static u32 rt_cycles_to_us(u32 cycles)
{
    return cycles / cycles_per_us;
}

#if RT_PI_TEST
/*
 * P13.5/P13.6 优先级反转夹具：
 * - pilow（RT 3）先拿锁，记录拿锁瞬间的有效优先级，然后阻塞等 pi_go；
 * - pimed（RT 1）在 pi_go 后 CPU-bound 3 tick；
 * - rtctl（RT 0）拿锁时若没有继承/天花板，会被 pimed 拖到约 30ms；
 *   等待者 PI 或立即天花板生效时，pilow 先跑完 1.5ms 临界区再释放。
 */
static void rt_pi_low(void)
{
    u32 start;

    if (rt_mutex_lock(&pi_mutex) != 0) {
        pi_low_locked = 2;
        for (;;) (void)task_block();
    }
    pi_lock_p = (u32)task_priority_get(0);
    pi_low_locked = 1;
    while (!pi_go) (void)task_block();

    start = tsc_read32();
    rt_work(start, cycles_per_us * 1500u);
    (void)rt_mutex_unlock(&pi_mutex);
    for (;;) (void)task_block();
}

static void rt_pi_med(void)
{
    u32 start = task_tick_total();

    while (!pi_med_stop && (u32)(task_tick_total() - start) < 3u)
        __asm__ __volatile__("pause" ::: "memory");
    pi_med_ticks = task_tick_total() - start;
    for (;;) (void)task_block();
}

static void rt_pi_run(void)
{
    const char *rc;
    u32 wait_start;
    int low_pid;

    rt_mutex_init(&pi_mutex, RT_PI_MODE == 1,
                  RT_PI_MODE == 2 ? RT_PI_CEILING : RT_MUTEX_NO_CEILING);
    pi_go = 0;
    pi_low_locked = 0;
    pi_med_stop = 0;
    pi_med_ticks = 0;
    pi_lock_p = 0;

    rc = task_create(3, "pilow", rt_pi_low, AEVUM_STACK_PROBE, &pi_low_task);
    if (rc) {
        out("PI_STAT create_low=");
        out(rc);
        out("\n");
        return;
    }
    out("PI_STEP low_created\n");
    task_set_rt(pi_low_task);
    low_pid = task_pid_of(pi_low_task);

    (void)task_sleep_ticks(2);
    out("PI_STEP low_wake locked=");
    out_u32(pi_low_locked);
    out("\n");
    if (!pi_low_locked) {
        out("PI_STAT low_lock=0 mode=");
        out_u32(RT_PI_MODE);
        out("\n");
        return;
    }

    rc = task_create(1, "pimed", rt_pi_med, AEVUM_STACK_DUEL_B, &pi_med_task);
    if (rc) {
        out("PI_STAT create_med=");
        out(rc);
        out("\n");
        return;
    }
    out("PI_STEP med_created\n");
    task_set_rt(pi_med_task);

    pi_go = 1;
    (void)task_wake(low_pid);
    out("PI_STEP low_unblocked\n");
    wait_start = tsc_read32();
    pi_rc = rt_mutex_lock(&pi_mutex);
    out("PI_STEP locked\n");
    pi_wait_cycles = tsc_read32() - wait_start;
    pi_med_stop = 1;

    rt_mutex_stats(&pi_mutex, &pi_locks, &pi_waits, &pi_boosts, &pi_restores);
    out("PI_STAT mode=");
    out_u32(RT_PI_MODE);
    out(" pi=");
    out_u32(RT_PI_MODE == 1 ? 1u : 0u);
    out(" rc=");
    out_u32(pi_rc < 0 ? (u32)(-pi_rc) : 0u);
    out(" wait_us=");
    out_u32(rt_cycles_to_us(pi_wait_cycles));
    out(" low_lock=");
    out_u32(pi_low_locked);
    out(" lock_p=");
    out_u32(pi_lock_p);
    out(" low_p=");
    out_u32((u32)task_priority_get(low_pid));
    out(" med_ticks=");
    out_u32(pi_med_ticks);
    out(" locks=");
    out_u32(pi_locks);
    out(" waits=");
    out_u32(pi_waits);
    out(" boost=");
    out_u32(pi_boosts);
    out(" restore=");
    out_u32(pi_restores);
    out("\n");
}
#endif

#if RT_LOCK_STRESS
/*
 * P13.8/P13.14：无竞争的三层锁压力。每轮 A->B，B->A LIFO 解锁；
 * 第一轮在持 A/B 时先拿 C，再验证第四把锁 D=-1、乱序解锁 A=-1，
 * 随后释放 C 回到 A/B 两层循环。
 */
static struct rt_mutex lock_stress_a;
static struct rt_mutex lock_stress_b;
static struct rt_mutex lock_stress_c;
static struct rt_mutex lock_stress_d;

static void rt_lock_stress_run(void)
{
    u32 i;
    u32 err = 0;
    u32 a_locks, a_waits, a_boosts, a_restores;
    u32 b_locks, b_waits, b_boosts, b_restores;
    int third = 0;
    int fourth = 0;
    int lifo = 0;

    rt_mutex_init(&lock_stress_a, 0, RT_MUTEX_NO_CEILING);
    rt_mutex_init(&lock_stress_b, 0, RT_MUTEX_NO_CEILING);
    rt_mutex_init(&lock_stress_c, 0, RT_MUTEX_NO_CEILING);
    rt_mutex_init(&lock_stress_d, 0, RT_MUTEX_NO_CEILING);

    for (i = 0; i < 1000u; i++) {
        if (rt_mutex_lock(&lock_stress_a) != 0) {
            err = 1;
            break;
        }
        if (rt_mutex_lock(&lock_stress_b) != 0) {
            (void)rt_mutex_unlock(&lock_stress_a);
            err = 2;
            break;
        }
        if (i == 0) {
            third = rt_mutex_lock(&lock_stress_c);
            fourth = rt_mutex_lock(&lock_stress_d);
            lifo = rt_mutex_unlock(&lock_stress_a);
            if (rt_mutex_unlock(&lock_stress_c) != 0) err = 5;
        }
        if (rt_mutex_unlock(&lock_stress_b) != 0) err = 3;
        if (rt_mutex_unlock(&lock_stress_a) != 0) err = 4;
    }

    rt_mutex_stats(&lock_stress_a, &a_locks, &a_waits, &a_boosts, &a_restores);
    rt_mutex_stats(&lock_stress_b, &b_locks, &b_waits, &b_boosts, &b_restores);
    out("LOCK_STRESS loops=1000 err=");
    out_u32(err);
    out(" third=");
    out_i32(third);
    out(" fourth=");
    out_i32(fourth);
    out(" lifo=");
    out_i32(lifo);
    out(" depth=");
    out_u32((u32)task_rt_mutex_held_depth(task_current()));
    out(" a_locks=");
    out_u32(a_locks);
    out(" b_locks=");
    out_u32(b_locks);
    out(" a_waits=");
    out_u32(a_waits);
    out(" b_waits=");
    out_u32(b_waits);
    out(" a_boost=");
    out_u32(a_boosts);
    out(" b_boost=");
    out_u32(b_boosts);
    out(" a_restore=");
    out_u32(a_restores);
    out(" b_restore=");
    out_u32(b_restores);
    out("\n");
}
#endif

#if RT_LOCK_CONTEND
/*
 * P13.11：有竞争、跨优先级的两层锁矩阵。
 * - locklow（RT 3）先持 A->B，等 go 后做 1000 轮短临界区；
 * - lockmed（RT 1）在 go 后空转最多 3 tick，制造优先级反转压力；
 * - 主控（RT 0）在 low 持锁时抢 A，随后与 low 交替持 A->B。
 * PI 关闭时主控的首次等锁应被 lockmed 拖到约 30ms；PI 开启时应只等
 * low 的短临界区，且 lockmed 拿不到 CPU。三层契约（第三把锁 0、第四把
 * 锁 -1、乱序解锁 -1、最终 depth=0）在竞争循环里再检查一次；A/B 两层
 * 竞争矩阵保持不变。
 */
static struct rt_mutex contend_a;
static struct rt_mutex contend_b;
static struct rt_mutex contend_c;
static struct rt_mutex contend_d;
static struct task_struct *contend_low_task;
static struct task_struct *contend_med_task;
static volatile u32 contend_go;
static volatile u32 contend_stop;
static volatile u32 contend_low_ready;
static volatile u32 contend_low_done;
static volatile u32 contend_low_rounds;
static volatile u32 contend_low_err;
static volatile u32 contend_med_ticks;
static volatile u32 contend_turn;
static volatile u32 contend_high_parked;
static int contend_high_pid;
static int contend_third = 0;
static int contend_fourth = 0;
static int contend_lifo = 0;

static void rt_lock_contend_low(void)
{
    u32 i;
    u32 start;

    if (rt_mutex_lock(&contend_a) != 0) {
        contend_low_err = 1;
        contend_low_ready = 1;
        for (;;) (void)task_block();
    }
    if (rt_mutex_lock(&contend_b) != 0) {
        (void)rt_mutex_unlock(&contend_a);
        contend_low_err = 2;
        contend_low_ready = 1;
        for (;;) (void)task_block();
    }

    contend_third = rt_mutex_lock(&contend_c);
    contend_fourth = rt_mutex_lock(&contend_d);
    contend_lifo = rt_mutex_unlock(&contend_a);
    if (rt_mutex_unlock(&contend_c) != 0) contend_low_err = 7;
    contend_low_ready = 1;
    while (!contend_go) (void)task_block();

    for (i = 0; i < (u32)RT_LOCK_CONTEND_ROUNDS; i++) {
        if (i != 0) {
            if (rt_mutex_lock(&contend_a) != 0) {
                contend_low_err = 3;
                break;
            }
            if (rt_mutex_lock(&contend_b) != 0) {
                (void)rt_mutex_unlock(&contend_a);
                contend_low_err = 4;
                break;
            }
        }
        /*
         * 先让主控看到 A 被占并阻塞，低任务随后才跑完临界区释放；
         * 这样每轮都产生一次真实等待和继承，而不是解锁后立刻重抢。
         */
        contend_turn = 1;
        if (contend_high_parked) (void)task_wake(contend_high_pid);
        (void)task_yield();
        start = tsc_read32();
        rt_work(start, cycles_per_us * 20u);
        if (rt_mutex_unlock(&contend_b) != 0) contend_low_err = 5;
        if (rt_mutex_unlock(&contend_a) != 0) contend_low_err = 6;
        contend_low_rounds++;
        if (i + 1u < (u32)RT_LOCK_CONTEND_ROUNDS) {
            while (contend_turn != 0) (void)task_block();
        }
    }
    contend_low_done = 1;
    for (;;) (void)task_block();
}

static void rt_lock_contend_med(void)
{
    u32 start = task_tick_total();

    while (!contend_stop && (u32)(task_tick_total() - start) < 3u)
        __asm__ __volatile__("pause" ::: "memory");
    contend_med_ticks = task_tick_total() - start;
    for (;;) (void)task_block();
}

static void rt_lock_contend_run(void)
{
    const char *rc;
    u32 i;
    u32 t;
    u32 wait_start;
    u32 wait_cycles = 0;
    u32 high_rounds = 0;
    u32 high_err = 0;
    u32 med_snapshot = 0;
    u32 a_locks, a_waits, a_boosts, a_restores;
    u32 b_locks, b_waits, b_boosts, b_restores;
    int low_pid;
    int lock_rc;

    rt_mutex_init(&contend_a, RT_LOCK_CONTEND_PI, RT_LOCK_CONTEND_CEIL);
    rt_mutex_init(&contend_b, RT_LOCK_CONTEND_PI, RT_LOCK_CONTEND_CEIL);
    rt_mutex_init(&contend_c, 0, RT_MUTEX_NO_CEILING);
    rt_mutex_init(&contend_d, 0, RT_MUTEX_NO_CEILING);
    contend_go = 0;
    contend_stop = 0;
    contend_low_ready = 0;
    contend_low_done = 0;
    contend_low_rounds = 0;
    contend_low_err = 0;
    contend_med_ticks = 0;
    contend_turn = 0;
    contend_high_parked = 0;
    contend_high_pid = task_pid_of(task_current());
    contend_third = 0;
    contend_fourth = 0;
    contend_lifo = 0;

    rc = task_create(3, "locklow", rt_lock_contend_low,
                     AEVUM_STACK_PROBE, &contend_low_task);
    if (rc) {
        out("LOCK_CONTEND create_low=");
        out(rc);
        out("\n");
        return;
    }
    task_set_rt(contend_low_task);
    low_pid = task_pid_of(contend_low_task);

    (void)task_sleep_ticks(2);
    if (!contend_low_ready) {
        out("LOCK_CONTEND low_ready=0\n");
        return;
    }
    if (contend_low_err) {
        out("LOCK_CONTEND low_lock_err=");
        out_u32(contend_low_err);
        out("\n");
        return;
    }

    rc = task_create(1, "lockmed", rt_lock_contend_med,
                     AEVUM_STACK_DUEL_B, &contend_med_task);
    if (rc) {
        out("LOCK_CONTEND create_med=");
        out(rc);
        out("\n");
        return;
    }
    task_set_rt(contend_med_task);

    contend_go = 1;
    (void)task_wake(low_pid);

    /*
     * low 还持着 A->B。主控先抢 A：PI 关闭时 lockmed 会先跑 3 tick，
     * PI 开启时 low 先完成一轮再释放。
     */
    wait_start = tsc_read32();
    lock_rc = rt_mutex_lock(&contend_a);
    if (lock_rc == 0) wait_cycles = tsc_read32() - wait_start;

    /*
     * 中优先级只在主控首次等锁的窗口里保持可运行；一旦首次拿到 A，
     * 立刻关门，避免后续交接窗口把 med 的 tick 算进反转统计。
     */
    med_snapshot = contend_med_ticks;
    contend_stop = 1;

    if (lock_rc == 0) {
        for (i = 0; i < (u32)RT_LOCK_CONTEND_ROUNDS; i++) {
            if (i != 0) {
                if (rt_mutex_lock(&contend_a) != 0) {
                    high_err = 1;
                    break;
                }
            }
            if (rt_mutex_lock(&contend_b) != 0) {
                (void)rt_mutex_unlock(&contend_a);
                high_err = 2;
                break;
            }
            wait_start = tsc_read32();
            rt_work(wait_start, cycles_per_us * 20u);
            if (rt_mutex_unlock(&contend_b) != 0) high_err = 3;
            if (rt_mutex_unlock(&contend_a) != 0) high_err = 4;
            high_rounds++;
            if (i + 1u < (u32)RT_LOCK_CONTEND_ROUNDS) {
                contend_turn = 0;
                contend_high_parked = 1;
                (void)task_wake(low_pid);
                while (contend_turn != 1) (void)task_block();
                contend_high_parked = 0;
            }
        }
    } else {
        high_err = 5;
    }

    med_snapshot = contend_med_ticks;
    contend_stop = 1;
    for (t = 0; t < 200u && !contend_low_done; t++)
        (void)task_sleep_ticks(1);

    rt_mutex_stats(&contend_a, &a_locks, &a_waits, &a_boosts, &a_restores);
    rt_mutex_stats(&contend_b, &b_locks, &b_waits, &b_boosts, &b_restores);

    out("LOCK_CONTEND pi=");
    out_u32(RT_LOCK_CONTEND_PI);
    out(" ceil=");
    out_i32((int)RT_LOCK_CONTEND_CEIL);
    out(" rc=");
    out_u32(lock_rc < 0 ? (u32)(-lock_rc) : 0u);
    out(" wait_us=");
    out_u32(rt_cycles_to_us(wait_cycles));
    out(" med_ticks=");
    out_u32(med_snapshot);
    out(" lo=");
    out_u32(contend_low_rounds);
    out(" hi=");
    out_u32(high_rounds);
    out(" err=");
    out_u32(contend_low_err * 100u + high_err);
    out(" third=");
    out_i32(contend_third);
    out(" fourth=");
    out_i32(contend_fourth);
    out(" lifo=");
    out_i32(contend_lifo);
    out(" depth=");
    out_u32((u32)task_rt_mutex_held_depth(0));
    out(" low_depth=");
    out_u32((u32)task_rt_mutex_held_depth(contend_low_task));
    out(" high_depth=");
    out_u32((u32)task_rt_mutex_held_depth(0));
    out(" a_locks=");
    out_u32(a_locks);
    out(" b_locks=");
    out_u32(b_locks);
    out(" a_waits=");
    out_u32(a_waits);
    out(" b_waits=");
    out_u32(b_waits);
    out(" a_boost=");
    out_u32(a_boosts);
    out(" b_boost=");
    out_u32(b_boosts);
    out(" a_restore=");
    out_u32(a_restores);
    out(" b_restore=");
    out_u32(b_restores);
    out(" low_p=");
    out_u32((u32)task_priority_get(low_pid));
    out("\n");
}
#endif

#if RT_LOCK_PRIO
/*
 * P13.12：同一把 RT 锁上的多等待者选序。
 * - RT3 holder 先持锁并阻塞；
 * - RT2、RT1、RT0 按这个逆序入队，FIFO 会先放 RT2；
 * - 优先级模式应先放 RT0，再 RT1，最后 RT2。
 * 三个等待者必须同时处于 BLOCKED 才释放，depth 由 wait_queue_depth 直接
 * 读出，避免把“串行等锁”误当成并发排队。
 */
static struct rt_mutex prio_mutex;
static struct task_struct *prio_holder_task;
static struct task_struct *prio_waiter_task[3];
static volatile u32 prio_held;
static volatile u32 prio_holder_done;
static volatile u32 prio_release;
static volatile u32 prio_start[3];
static volatile u32 prio_ready[3];
static volatile u32 prio_entered[3];
static volatile u32 prio_order[3];
static volatile u32 prio_seq;
static volatile u32 prio_done;
static volatile u32 prio_err;
static u32 prio_depth;
static u32 prio_end_depth;
static int prio_holder_pid;
static int prio_waiter_pid[3];

static int rt_lock_prio_started(void *ctx)
{
    return *(volatile u32 *)ctx != 0;
}

static const char *rt_lock_prio_create(const char *name, int priority,
                                       void (*entry)(void *), void *arg,
                                       struct task_struct **out)
{
    u32 stack_top = kernel_stack_alloc();
    const char *rc;

    if (!stack_top) return "stack";
    rc = task_create_kernel_arg(priority, name, entry, arg, stack_top, out);
    if (rc) {
        kernel_stack_free(stack_top);
        return rc;
    }
    task_set_rt(*out);
    return 0;
}

static void rt_lock_prio_holder(void *arg)
{
    (void)arg;
    if (rt_mutex_lock(&prio_mutex) != 0) {
        prio_err++;
        prio_held = 1;
        for (;;) (void)task_block();
    }
    prio_held = 1;
    while (!prio_release) (void)task_block();
    if (rt_mutex_unlock(&prio_mutex) != 0) prio_err++;
    prio_holder_done = 1;
    for (;;) (void)task_block();
}

static void rt_lock_prio_waiter(void *arg)
{
    u32 idx = (u32)arg;
    int rc;

    prio_ready[idx] = 1;
    (void)task_block_until(rt_lock_prio_started, (void *)&prio_start[idx]);
    prio_entered[idx] = 1;
    rc = rt_mutex_lock(&prio_mutex);
    if (rc != 0) {
        prio_err++;
        prio_done++;
        for (;;) (void)task_block();
    }
    prio_order[idx] = ++prio_seq;
    if (rt_mutex_unlock(&prio_mutex) != 0) prio_err++;
    prio_done++;
    for (;;) (void)task_block();
}

static void rt_lock_prio_run(void)
{
    const char *rc;
    u32 i;
    u32 t;
    u32 depth;
    u32 locks, waits, boosts, restores;

    rt_mutex_init(&prio_mutex, 1, RT_MUTEX_NO_CEILING);
    wait_queue_set_priority(&prio_mutex.waiters, RT_LOCK_PRIO_ORDER);
    prio_held = 0;
    prio_holder_done = 0;
    prio_release = 0;
    prio_seq = 0;
    prio_done = 0;
    prio_err = 0;
    prio_depth = 0;
    prio_end_depth = 0;
    for (i = 0; i < 3u; i++) {
        prio_start[i] = 0;
        prio_ready[i] = 0;
        prio_entered[i] = 0;
        prio_order[i] = 0;
        prio_waiter_task[i] = 0;
        prio_waiter_pid[i] = 0;
    }

    rc = rt_lock_prio_create("priohold", 3, rt_lock_prio_holder, 0,
                             &prio_holder_task);
    if (rc) {
        out("LOCK_PRIO create_holder=");
        out(rc);
        out("\n");
        return;
    }
    prio_holder_pid = task_pid_of(prio_holder_task);
    for (i = 0; i < 50u && !prio_held; i++)
        (void)task_sleep_ticks(1);
    if (!prio_held) {
        out("LOCK_PRIO held=0\n");
        return;
    }

    for (i = 0; i < 3u; i++) {
        rc = rt_lock_prio_create(i == 0 ? "priow0" :
                                 i == 1 ? "priow1" : "priow2",
                                 (int)i, rt_lock_prio_waiter,
                                 (void *)(u32)i, &prio_waiter_task[i]);
        if (rc) {
            out("LOCK_PRIO create_waiter=");
            out(rc);
            out("\n");
            return;
        }
        prio_waiter_pid[i] = task_pid_of(prio_waiter_task[i]);
    }

    for (i = 0; i < 3u; i++) {
        for (t = 0; t < 50u && !prio_ready[i]; t++)
            (void)task_sleep_ticks(1);
        if (!prio_ready[i]) {
            out("LOCK_PRIO ready=0\n");
            return;
        }
    }

    /*
     * 逆优先级入队：RT2 先拿 ticket 1，RT1 ticket 2，RT0 ticket 3。
     * 每步等到该等待者真正 BLOCKED 再放行下一个，保证 depth 递增。
     */
    depth = 0;
    for (i = 0; i < 3u; i++) {
        u32 idx = 2u - i;
        prio_start[idx] = 1;
        (void)task_wake(prio_waiter_pid[idx]);
        for (t = 0; t < 50u; t++) {
            depth = wait_queue_depth(&prio_mutex.waiters);
            if (depth >= i + 1u) break;
            (void)task_sleep_ticks(1);
        }
        if (depth < i + 1u) {
            prio_err++;
            break;
        }
    }
    prio_depth = depth;

    prio_release = 1;
    (void)task_wake(prio_holder_pid);
    for (t = 0; t < 200u && prio_done < 3u; t++)
        (void)task_sleep_ticks(1);
    prio_end_depth = wait_queue_depth(&prio_mutex.waiters);

    rt_mutex_stats(&prio_mutex, &locks, &waits, &boosts, &restores);
    out("LOCK_PRIO mode=");
    out_u32(RT_LOCK_PRIO_ORDER);
    out(" order=");
    for (i = 0; i < 3u; i++) {
        if (i) out(",");
        out_u32(prio_order[i]);
    }
    out(" depth=");
    out_u32(prio_depth);
    out(" end_depth=");
    out_u32(prio_end_depth);
    out(" locks=");
    out_u32(locks);
    out(" waits=");
    out_u32(waits);
    out(" boost=");
    out_u32(boosts);
    out(" restore=");
    out_u32(restores);
    out(" err=");
    out_u32(prio_err);
    out(" done=");
    out_u32(prio_done);
    out(" holder_p=");
    out_u32((u32)task_priority_get(prio_holder_pid));
    out("\n");
}
#endif

#if RT_CHAIN_STRESS
/*
 * P13.13：内层 B 的真实竞争 + 1000 轮 PI 链。
 *
 * 三个任务：
 * - pstressmed（RT1）先拿 B，等 med_release；释放后等 med_next 再拿 B；
 * - pstresslow（RT3）先拿 A，然后等 B；拿到 B 后做 20us 临界区，释放 B、A；
 * - 主控（RT0）每轮等 A，形成 high -> low(A) -> med(B) 的两层链。
 *
 * 每轮顺序：low 先阻塞在 B 上，主控再等 A。这样 med 在 low 等 B 时只被
 * 提升到 RT3；主控等 A 后 chain=1 才把 med 提升到 RT0，chain=0 只提升
 * low。med 在释放 B 时读到的有效优先级就是 chain 是否传播的直接证据。
 * 1000 轮由 low_rounds 和 med_b_seq 两个序号闭环；主控每轮等观测任务
 * 回报 depth=1，确认 low 真的阻塞在 B 上，不是拿锁失败或串行通过。
 */
static struct rt_mutex chain_stress_a;
static struct rt_mutex chain_stress_b;
static struct task_struct *chain_stress_low_task;
static struct task_struct *chain_stress_med_task;
static struct task_struct *chain_stress_observer_task;

static volatile u32 chain_stress_med_b_seq;
static volatile u32 chain_stress_med_free_seq;
static volatile u32 chain_stress_med_release_seq;
static volatile u32 chain_stress_med_next_seq;
static volatile u32 chain_stress_low_a_seq;
static volatile u32 chain_stress_low_go_seq;
static volatile u32 chain_stress_low_next_seq;
static volatile u32 chain_stress_low_rounds;
static volatile u32 chain_stress_low_done;
static volatile u32 chain_stress_low_err;
static volatile u32 chain_stress_med_err;
static volatile u32 chain_stress_observe_req;
static volatile u32 chain_stress_observe_seen;
static volatile u32 chain_stress_observe_err;
static volatile u32 chain_stress_low_p;
static volatile u32 chain_stress_med_p;
static volatile u32 chain_stress_low_after;
static volatile u32 chain_stress_med_after;
static int chain_stress_main_pid;

static int rt_chain_stress_med_seq_ok(void *ctx)
{
    return chain_stress_med_b_seq >= *(u32 *)ctx;
}

static int rt_chain_stress_med_free_ok(void *ctx)
{
    return chain_stress_med_free_seq >= *(u32 *)ctx;
}

static int rt_chain_stress_low_seq_ok(void *ctx)
{
    return chain_stress_low_a_seq >= *(u32 *)ctx;
}

static int rt_chain_stress_low_rounds_ok(void *ctx)
{
    return chain_stress_low_rounds >= *(u32 *)ctx;
}

static int rt_chain_stress_observe_ok(void *ctx)
{
    return chain_stress_observe_seen >= *(u32 *)ctx;
}

static int rt_chain_stress_low_done_ok(void *ctx)
{
    (void)ctx;
    return chain_stress_low_done != 0;
}

static const char *rt_chain_stress_create(const char *name, int priority,
                                          void (*entry)(void *),
                                          struct task_struct **out)
{
    u32 stack_top = kernel_stack_alloc();
    const char *rc;

    if (!stack_top) return "stack";
    rc = task_create_kernel_arg(priority, name, entry, 0, stack_top, out);
    if (rc) {
        kernel_stack_free(stack_top);
        return rc;
    }
    task_set_rt(*out);
    return 0;
}

static void rt_chain_stress_observer(void *arg)
{
    u32 req;
    u32 t;

    (void)arg;
    for (;;) {
        while (chain_stress_observe_req == chain_stress_observe_seen)
            (void)task_block();
        req = chain_stress_observe_req;
        for (t = 0; t < 50u; t++) {
            if (wait_queue_depth(&chain_stress_b.waiters) >= 1u) break;
            (void)task_yield();
        }
        if (t >= 50u) chain_stress_observe_err++;
        chain_stress_observe_seen = req;
        (void)task_wake(chain_stress_main_pid);
    }
}

static void rt_chain_stress_med(void *arg)
{
    u32 round;

    (void)arg;
    for (round = 1u;; round++) {
        if (rt_mutex_lock(&chain_stress_b) != 0) {
            chain_stress_med_err++;
            for (;;) (void)task_block();
        }
        chain_stress_med_b_seq = round;
        (void)task_wake(chain_stress_main_pid);
        while (chain_stress_med_release_seq < round) (void)task_block();
        chain_stress_med_p = (u32)task_priority_get(0);
        if (rt_mutex_unlock(&chain_stress_b) != 0) chain_stress_med_err++;
        chain_stress_med_after = (u32)task_priority_get(0);
        chain_stress_med_free_seq = round;
        (void)task_wake(chain_stress_main_pid);

        if (round >= (u32)RT_CHAIN_STRESS_ROUNDS) {
            for (;;) (void)task_block();
        }
        while (chain_stress_med_next_seq < round) (void)task_block();
    }
}

static void rt_chain_stress_low(void *arg)
{
    u32 round;
    u32 start;

    (void)arg;
    if (rt_mutex_lock(&chain_stress_a) != 0) {
        chain_stress_low_err++;
        for (;;) (void)task_block();
    }
    chain_stress_low_a_seq = 1;
    (void)task_wake(chain_stress_main_pid);

    for (round = 1u; round <= (u32)RT_CHAIN_STRESS_ROUNDS; round++) {
        while (chain_stress_med_b_seq < round) (void)task_block();
        while (chain_stress_low_go_seq < round) (void)task_block();

        if (rt_mutex_lock(&chain_stress_b) != 0) {
            chain_stress_low_err++;
            break;
        }
        chain_stress_low_p = (u32)task_priority_get(0);
        start = tsc_read32();
        rt_work(start, cycles_per_us * 20u);
        if (rt_mutex_unlock(&chain_stress_b) != 0) chain_stress_low_err++;
        if (rt_mutex_unlock(&chain_stress_a) != 0) chain_stress_low_err++;
        chain_stress_low_after = (u32)task_priority_get(0);
        chain_stress_low_rounds++;
        (void)task_wake(chain_stress_main_pid);

        if (round >= (u32)RT_CHAIN_STRESS_ROUNDS) break;
        while (chain_stress_low_next_seq < round) (void)task_block();
        if (rt_mutex_lock(&chain_stress_a) != 0) {
            chain_stress_low_err++;
            break;
        }
        chain_stress_low_a_seq = round + 1u;
        (void)task_wake(chain_stress_main_pid);
    }
    chain_stress_low_done = 1;
    (void)task_wake(chain_stress_main_pid);
    for (;;) (void)task_block();
}

static void rt_chain_stress_run(void)
{
    const char *rc;
    u32 i;
    u32 one;
    u32 depth;
    u32 b_depth = 0;
    u32 high_err = 0;
    u32 held = 0;
    u32 wait_cycles = 0;
    u32 wait_start;
    u32 a_locks, a_waits, a_boosts, a_restores;
    u32 b_locks, b_waits, b_boosts, b_restores;
    int brc;
    int lock_rc;
    int low_pid = 0;
    int med_pid = 0;
    int obs_pid = 0;

    rt_mutex_init(&chain_stress_a, 1, RT_MUTEX_NO_CEILING);
    rt_mutex_init(&chain_stress_b, 1, RT_MUTEX_NO_CEILING);
    rt_mutex_set_chain(&chain_stress_a, RT_CHAIN_STRESS_CHAIN);
    rt_mutex_set_chain(&chain_stress_b, RT_CHAIN_STRESS_CHAIN);

    chain_stress_med_b_seq = 0;
    chain_stress_med_free_seq = 0;
    chain_stress_med_release_seq = 0;
    chain_stress_med_next_seq = 0;
    chain_stress_low_a_seq = 0;
    chain_stress_low_go_seq = 0;
    chain_stress_low_next_seq = 0;
    chain_stress_low_rounds = 0;
    chain_stress_low_done = 0;
    chain_stress_low_err = 0;
    chain_stress_med_err = 0;
    chain_stress_observe_req = 0;
    chain_stress_observe_seen = 0;
    chain_stress_observe_err = 0;
    chain_stress_low_p = 9;
    chain_stress_med_p = 9;
    chain_stress_low_after = 9;
    chain_stress_med_after = 9;
    chain_stress_main_pid = task_pid_of(task_current());

    rc = rt_chain_stress_create("pstressmed", 1, rt_chain_stress_med,
                                &chain_stress_med_task);
    if (rc) {
        out("CHAIN_STRESS create_med=");
        out(rc);
        out("\n");
        return;
    }
    med_pid = task_pid_of(chain_stress_med_task);
    one = 1;
    while (!chain_stress_med_b_seq) {
        brc = task_block_until(rt_chain_stress_med_seq_ok, &one);
        if (brc < 0) {
            out("CHAIN_STRESS med_b=0\n");
            return;
        }
    }

    rc = rt_chain_stress_create("pstresslow", 3, rt_chain_stress_low,
                                &chain_stress_low_task);
    if (rc) {
        out("CHAIN_STRESS create_low=");
        out(rc);
        out("\n");
        return;
    }
    low_pid = task_pid_of(chain_stress_low_task);
    while (!chain_stress_low_a_seq) {
        brc = task_block_until(rt_chain_stress_low_seq_ok, &one);
        if (brc < 0) {
            out("CHAIN_STRESS low_a=0\n");
            return;
        }
    }

    rc = rt_chain_stress_create("pstressobs", 3, rt_chain_stress_observer,
                                &chain_stress_observer_task);
    if (rc) {
        out("CHAIN_STRESS create_obs=");
        out(rc);
        out("\n");
        return;
    }
    obs_pid = task_pid_of(chain_stress_observer_task);

    for (i = 1u; i <= (u32)RT_CHAIN_STRESS_ROUNDS; i++) {
        while (chain_stress_low_a_seq < i) {
            brc = task_block_until(rt_chain_stress_low_seq_ok, &i);
            if (brc < 0) { high_err = 1; break; }
        }
        if (high_err) break;
        while (chain_stress_med_b_seq < i) {
            brc = task_block_until(rt_chain_stress_med_seq_ok, &i);
            if (brc < 0) { high_err = 1; break; }
        }
        if (high_err) break;

        chain_stress_low_go_seq = i;
        (void)task_wake(low_pid);
        chain_stress_observe_req = i;
        (void)task_wake(obs_pid);
        while (chain_stress_observe_seen < i) {
            brc = task_block_until(rt_chain_stress_observe_ok, &i);
            if (brc < 0) { high_err = 2; break; }
        }
        if (high_err) break;

        depth = wait_queue_depth(&chain_stress_b.waiters);
        if (depth < 1u) {
            high_err = 3;
            break;
        }
        if (depth > b_depth) b_depth = depth;

        chain_stress_med_release_seq = i;
        (void)task_wake(med_pid);
        wait_start = tsc_read32();
        lock_rc = rt_mutex_lock(&chain_stress_a);
        if (lock_rc != 0) {
            high_err = 4;
            break;
        }
        wait_cycles += tsc_read32() - wait_start;
        held = 1;

        while (chain_stress_low_rounds < i) {
            brc = task_block_until(rt_chain_stress_low_rounds_ok, &i);
            if (brc < 0) { high_err = 5; break; }
        }
        if (high_err) break;
        while (chain_stress_med_free_seq < i) {
            brc = task_block_until(rt_chain_stress_med_free_ok, &i);
            if (brc < 0) { high_err = 6; break; }
        }
        if (high_err) break;

        if (i < (u32)RT_CHAIN_STRESS_ROUNDS) {
            chain_stress_med_next_seq = i;
            (void)task_wake(med_pid);
            one = i + 1u;
            while (chain_stress_med_b_seq < i + 1u) {
                brc = task_block_until(rt_chain_stress_med_seq_ok, &one);
                if (brc < 0) { high_err = 7; break; }
            }
            if (high_err) break;
        }

        if (rt_mutex_unlock(&chain_stress_a) != 0) {
            high_err = 8;
            break;
        }
        held = 0;

        if (i < (u32)RT_CHAIN_STRESS_ROUNDS) {
            chain_stress_low_next_seq = i;
            (void)task_wake(low_pid);
            one = i + 1u;
            while (chain_stress_low_a_seq < i + 1u) {
                brc = task_block_until(rt_chain_stress_low_seq_ok, &one);
                if (brc < 0) { high_err = 9; break; }
            }
            if (high_err) break;
        }
    }

    if (held) (void)rt_mutex_unlock(&chain_stress_a);
    while (!chain_stress_low_done) {
        brc = task_block_until(rt_chain_stress_low_done_ok, &one);
        if (brc < 0) break;
    }

    rt_mutex_stats(&chain_stress_a, &a_locks, &a_waits, &a_boosts, &a_restores);
    rt_mutex_stats(&chain_stress_b, &b_locks, &b_waits, &b_boosts, &b_restores);

    out("CHAIN_STRESS chain=");
    out_u32(RT_CHAIN_STRESS_CHAIN);
    out(" rounds=");
    out_u32(RT_CHAIN_STRESS_ROUNDS);
    out(" done=");
    out_u32(chain_stress_low_done);
    out(" err=");
    out_u32(high_err * 10000u + chain_stress_low_err * 100u +
            chain_stress_med_err);
    out(" high_err=");
    out_u32(high_err);
    out(" low_err=");
    out_u32(chain_stress_low_err);
    out(" med_err=");
    out_u32(chain_stress_med_err);
    out(" obs_err=");
    out_u32(chain_stress_observe_err);
    out(" a_locks=");
    out_u32(a_locks);
    out(" b_locks=");
    out_u32(b_locks);
    out(" a_waits=");
    out_u32(a_waits);
    out(" b_waits=");
    out_u32(b_waits);
    out(" a_boost=");
    out_u32(a_boosts);
    out(" b_boost=");
    out_u32(b_boosts);
    out(" a_restore=");
    out_u32(a_restores);
    out(" b_restore=");
    out_u32(b_restores);
    out(" low_p=");
    out_u32(chain_stress_low_p);
    out(" med_p=");
    out_u32(chain_stress_med_p);
    out(" low_after=");
    out_u32(chain_stress_low_after);
    out(" med_after=");
    out_u32(chain_stress_med_after);
    out(" high_p=");
    out_u32((u32)task_priority_get(0));
    out(" b_depth=");
    out_u32(b_depth);
    out(" low_rounds=");
    out_u32(chain_stress_low_rounds);
    out(" wait_us=");
    out_u32(rt_cycles_to_us(wait_cycles));
    out("\n");
}
#endif

#if RT_CHAIN3
/*
 * P13.14：三层链 high -> low(A) -> med(B) -> c(C)。
 *
 * c(RT3) 持 C，等 c_release；med(RT2) 持 B 后阻塞在 C；low(RT3) 持 A 后
 * 阻塞在 B；主控(RT0) 等 A；观测任务(RT3) 在链形成后读取 A/B/C 三个
 * 队列深度和三个 owner 的有效优先级，再放行 c。所有门控用单调序号，
 * 避免布尔边沿让 owner 跳过或重复拿放锁。
 */
struct rt_c3_gate {
    volatile u32 *seq;
    u32 target;
};

static int rt_c3_gate_ok(void *ctx)
{
    struct rt_c3_gate *g = (struct rt_c3_gate *)ctx;
    return g && *g->seq >= g->target;
}

static struct rt_mutex c3_a_mutex;
static struct rt_mutex c3_b_mutex;
static struct rt_mutex c3_c_mutex;
static struct task_struct *c3_low_task;
static struct task_struct *c3_med_task;
static struct task_struct *c3_c_task;
static struct task_struct *c3_observer_task;

static volatile u32 c3_a_ready_seq;
static volatile u32 c3_b_ready_seq;
static volatile u32 c3_c_ready_seq;
static volatile u32 c3_low_go_seq;
static volatile u32 c3_med_next_seq;
static volatile u32 c3_low_next_seq;
static volatile u32 c3_c_next_seq;
static volatile u32 c3_c_release_seq;
static volatile u32 c3_warm_req;
static volatile u32 c3_warm_done;
static volatile u32 c3_low_blocked_seq;
static volatile u32 c3_observe_req;
static volatile u32 c3_observe_seen;
static volatile u32 c3_low_rounds;
static volatile u32 c3_med_rounds;
static volatile u32 c3_c_rounds;
static volatile u32 c3_low_done;
static volatile u32 c3_med_done;
static volatile u32 c3_c_done;
static volatile u32 c3_low_err;
static volatile u32 c3_med_err;
static volatile u32 c3_c_err;
static volatile u32 c3_obs_err;
static volatile u32 c3_low_p;
static volatile u32 c3_med_p;
static volatile u32 c3_c_p;
static volatile u32 c3_low_after;
static volatile u32 c3_med_after;
static volatile u32 c3_c_after;
static volatile u32 c3_a_depth;
static volatile u32 c3_b_depth;
static volatile u32 c3_c_depth;
static int c3_main_pid;
static int c3_low_pid;
static int c3_med_pid;
static int c3_c_pid;

static int rt_c3_all_done_ok(void *ctx)
{
    (void)ctx;
    return c3_low_done && c3_med_done && c3_c_done;
}

static int rt_c3_wait_seq(volatile u32 *seq, u32 target)
{
    struct rt_c3_gate g;
    int rc;

    g.seq = seq;
    g.target = target;
    while (*seq < target) {
        rc = task_block_until(rt_c3_gate_ok, &g);
        if (rc < 0) return rc;
    }
    return 0;
}

static const char *rt_c3_create(const char *name, int priority,
                                void (*entry)(void *),
                                struct task_struct **out)
{
    u32 stack_top = kernel_stack_alloc();
    const char *rc;

    if (!stack_top) return "stack";
    rc = task_create_kernel_arg(priority, name, entry, 0, stack_top, out);
    if (rc) {
        kernel_stack_free(stack_top);
        return rc;
    }
    task_set_rt(*out);
    return 0;
}

static void rt_c3_c_task(void *arg)
{
    u32 round;
    u32 start;

    (void)arg;
    if (rt_mutex_lock(&c3_c_mutex) != 0) {
        c3_c_err++;
        for (;;) (void)task_block();
    }
    c3_c_ready_seq = 1;
    (void)task_wake(c3_main_pid);

    for (round = 1u; round <= (u32)RT_CHAIN3_ROUNDS; round++) {
        if (rt_c3_wait_seq(&c3_c_release_seq, round) < 0) {
            c3_c_err++;
            break;
        }
        start = tsc_read32();
        rt_work(start, cycles_per_us * 20u);
        if (rt_mutex_unlock(&c3_c_mutex) != 0) c3_c_err++;
        c3_c_after = (u32)task_priority_get(0);
        c3_c_rounds = round;
        (void)task_wake(c3_main_pid);

        if (round >= (u32)RT_CHAIN3_ROUNDS) break;
        if (rt_c3_wait_seq(&c3_c_next_seq, round) < 0) {
            c3_c_err++;
            break;
        }
        if (rt_mutex_lock(&c3_c_mutex) != 0) {
            c3_c_err++;
            break;
        }
        c3_c_ready_seq = round + 1u;
        (void)task_wake(c3_main_pid);
    }
    c3_c_done = 1;
    (void)task_wake(c3_main_pid);
    for (;;) (void)task_block();
}

static void rt_c3_med_task(void *arg)
{
    u32 round;
    u32 start;

    (void)arg;
    for (round = 1u; round <= (u32)RT_CHAIN3_ROUNDS; round++) {
        if (rt_mutex_lock(&c3_b_mutex) != 0) {
            c3_med_err++;
            break;
        }
        c3_b_ready_seq = round;
        (void)task_wake(c3_main_pid);

        if (rt_mutex_lock(&c3_c_mutex) != 0) {
            c3_med_err++;
            break;
        }
        start = tsc_read32();
        rt_work(start, cycles_per_us * 20u);
        if (rt_mutex_unlock(&c3_c_mutex) != 0) c3_med_err++;
        c3_c_next_seq = round;
        (void)task_wake(c3_c_pid);
        if (rt_mutex_unlock(&c3_b_mutex) != 0) c3_med_err++;
        c3_med_after = (u32)task_priority_get(0);
        c3_med_rounds = round;
        (void)task_wake(c3_main_pid);

        if (round >= (u32)RT_CHAIN3_ROUNDS) break;
        if (rt_c3_wait_seq(&c3_med_next_seq, round) < 0) {
            c3_med_err++;
            break;
        }
    }
    c3_med_done = 1;
    (void)task_wake(c3_main_pid);
    for (;;) (void)task_block();
}

static void rt_c3_low_task_entry(void *arg)
{
    u32 round;
    u32 start;

    (void)arg;
    if (rt_mutex_lock(&c3_a_mutex) != 0) {
        c3_low_err++;
        for (;;) (void)task_block();
    }
    c3_a_ready_seq = 1;
    (void)task_wake(c3_main_pid);

    for (round = 1u; round <= (u32)RT_CHAIN3_ROUNDS; round++) {
        if (rt_c3_wait_seq(&c3_low_go_seq, round) < 0) {
            c3_low_err++;
            break;
        }
        if (rt_mutex_lock(&c3_b_mutex) != 0) {
            c3_low_err++;
            break;
        }
        start = tsc_read32();
        rt_work(start, cycles_per_us * 20u);
        if (rt_mutex_unlock(&c3_b_mutex) != 0) c3_low_err++;
        if (rt_mutex_unlock(&c3_a_mutex) != 0) c3_low_err++;
        c3_low_after = (u32)task_priority_get(0);
        c3_low_rounds = round;
        (void)task_wake(c3_main_pid);

        if (round >= (u32)RT_CHAIN3_ROUNDS) break;
        if (rt_c3_wait_seq(&c3_low_next_seq, round) < 0) {
            c3_low_err++;
            break;
        }
        if (rt_mutex_lock(&c3_a_mutex) != 0) {
            c3_low_err++;
            break;
        }
        c3_a_ready_seq = round + 1u;
        (void)task_wake(c3_main_pid);
    }
    c3_low_done = 1;
    (void)task_wake(c3_main_pid);
    for (;;) (void)task_block();
}

static void rt_c3_observer_task_entry(void *arg)
{
    u32 req;
    u32 t;

    (void)arg;
    while (c3_warm_req == 0)
        (void)task_block();
    for (t = 0; t < 80u; t++) {
        c3_c_depth = wait_queue_depth(&c3_c_mutex.waiters);
        if (c3_c_depth >= 1u) break;
        (void)task_yield();
    }
    if (t >= 80u) c3_obs_err++;
    c3_warm_done = 1;
    (void)task_wake(c3_main_pid);

    for (;;) {
        while (c3_observe_req == c3_observe_seen)
            (void)task_block();
        req = c3_observe_req;
        for (t = 0; t < 80u; t++) {
            c3_b_depth = wait_queue_depth(&c3_b_mutex.waiters);
            if (c3_b_depth >= 1u) break;
            (void)task_yield();
        }
        if (t >= 80u) c3_obs_err++;
        c3_low_blocked_seq = req;
        (void)task_wake(c3_main_pid);

        for (t = 0; t < 80u; t++) {
            c3_a_depth = wait_queue_depth(&c3_a_mutex.waiters);
            if (c3_a_depth >= 1u) break;
            (void)task_yield();
        }
        if (t >= 80u) c3_obs_err++;
        c3_b_depth = wait_queue_depth(&c3_b_mutex.waiters);
        c3_c_depth = wait_queue_depth(&c3_c_mutex.waiters);
        c3_low_p = (u32)task_priority_get(c3_low_pid);
        c3_med_p = (u32)task_priority_get(c3_med_pid);
        c3_c_p = (u32)task_priority_get(c3_c_pid);
        c3_observe_seen = req;
        c3_c_release_seq = req;
        (void)task_wake(c3_c_pid);
    }
}

static void rt_chain3_run(void)
{
    const char *rc;
    u32 i;
    u32 wait_cycles = 0;
    u32 wait_start;
    u32 held = 0;
    u32 high_err = 0;
    u32 a_locks, a_waits, a_boosts, a_restores;
    u32 b_locks, b_waits, b_boosts, b_restores;
    u32 c_locks, c_waits, c_boosts, c_restores;
    int brc;
    int lock_rc;

    rt_mutex_init(&c3_a_mutex, 1, RT_MUTEX_NO_CEILING);
    rt_mutex_init(&c3_b_mutex, 1, RT_MUTEX_NO_CEILING);
    rt_mutex_init(&c3_c_mutex, 1, RT_MUTEX_NO_CEILING);
    rt_mutex_set_chain(&c3_a_mutex, RT_CHAIN3_CHAIN);
    rt_mutex_set_chain(&c3_b_mutex, RT_CHAIN3_CHAIN);
    rt_mutex_set_chain(&c3_c_mutex, RT_CHAIN3_CHAIN);

    c3_a_ready_seq = 0;
    c3_b_ready_seq = 0;
    c3_c_ready_seq = 0;
    c3_low_go_seq = 0;
    c3_med_next_seq = 0;
    c3_low_next_seq = 0;
    c3_c_next_seq = 0;
    c3_c_release_seq = 0;
    c3_warm_req = 0;
    c3_warm_done = 0;
    c3_low_blocked_seq = 0;
    c3_observe_req = 0;
    c3_observe_seen = 0;
    c3_low_rounds = 0;
    c3_med_rounds = 0;
    c3_c_rounds = 0;
    c3_low_done = 0;
    c3_med_done = 0;
    c3_c_done = 0;
    c3_low_err = 0;
    c3_med_err = 0;
    c3_c_err = 0;
    c3_obs_err = 0;
    c3_low_p = 9;
    c3_med_p = 9;
    c3_c_p = 9;
    c3_low_after = 9;
    c3_med_after = 9;
    c3_c_after = 9;
    c3_a_depth = 0;
    c3_b_depth = 0;
    c3_c_depth = 0;
    c3_main_pid = task_pid_of(task_current());

    rc = rt_c3_create("p3c", 3, rt_c3_c_task, &c3_c_task);
    if (rc) {
        out("CHAIN3 create_c=");
        out(rc);
        out("\n");
        return;
    }
    c3_c_pid = task_pid_of(c3_c_task);
    brc = rt_c3_wait_seq(&c3_c_ready_seq, 1);
    if (brc < 0) {
        out("CHAIN3 wait_c=");
        out_i32(brc);
        out("\n");
        return;
    }

    rc = rt_c3_create("p3med", 2, rt_c3_med_task, &c3_med_task);
    if (rc) {
        out("CHAIN3 create_med=");
        out(rc);
        out("\n");
        return;
    }
    c3_med_pid = task_pid_of(c3_med_task);
    brc = rt_c3_wait_seq(&c3_b_ready_seq, 1);
    if (brc < 0) {
        out("CHAIN3 wait_b=");
        out_i32(brc);
        out("\n");
        return;
    }

    rc = rt_c3_create("p3low", 3, rt_c3_low_task_entry, &c3_low_task);
    if (rc) {
        out("CHAIN3 create_low=");
        out(rc);
        out("\n");
        return;
    }
    c3_low_pid = task_pid_of(c3_low_task);
    brc = rt_c3_wait_seq(&c3_a_ready_seq, 1);
    if (brc < 0) {
        out("CHAIN3 wait_a=");
        out_i32(brc);
        out("\n");
        return;
    }

    rc = rt_c3_create("p3obs", 3, rt_c3_observer_task_entry,
                      &c3_observer_task);
    if (rc) {
        out("CHAIN3 create_obs=");
        out(rc);
        out("\n");
        return;
    }

    c3_warm_req = 1;
    (void)task_wake(task_pid_of(c3_observer_task));
    brc = rt_c3_wait_seq(&c3_warm_done, 1);
    if (brc < 0) high_err = 4;

    for (i = 1u; i <= (u32)RT_CHAIN3_ROUNDS && !high_err; i++) {
        brc = rt_c3_wait_seq(&c3_a_ready_seq, i);
        if (brc < 0) { high_err = 4; break; }
        brc = rt_c3_wait_seq(&c3_b_ready_seq, i);
        if (brc < 0) { high_err = 5; break; }
        brc = rt_c3_wait_seq(&c3_c_ready_seq, i);
        if (brc < 0) { high_err = 6; break; }

        c3_low_go_seq = i;
        (void)task_wake(c3_low_pid);
        c3_observe_req = i;
        (void)task_wake(task_pid_of(c3_observer_task));

        brc = rt_c3_wait_seq(&c3_low_blocked_seq, i);
        if (brc < 0) { high_err = 7; break; }

        wait_start = tsc_read32();
        lock_rc = rt_mutex_lock(&c3_a_mutex);
        if (lock_rc != 0) { high_err = 8; break; }
        wait_cycles += tsc_read32() - wait_start;
        held = 1;

        brc = rt_c3_wait_seq(&c3_low_rounds, i);
        if (brc < 0) { high_err = 9; break; }
        brc = rt_c3_wait_seq(&c3_med_rounds, i);
        if (brc < 0) { high_err = 10; break; }
        brc = rt_c3_wait_seq(&c3_c_rounds, i);
        if (brc < 0) { high_err = 11; break; }
        brc = rt_c3_wait_seq(&c3_observe_seen, i);
        if (brc < 0) { high_err = 12; break; }

        if (i < (u32)RT_CHAIN3_ROUNDS) {
            brc = rt_c3_wait_seq(&c3_c_ready_seq, i + 1u);
            if (brc < 0) { high_err = 13; break; }
            c3_med_next_seq = i;
            (void)task_wake(c3_med_pid);
            c3_low_next_seq = i;
            (void)task_wake(c3_low_pid);
        }

        if (rt_mutex_unlock(&c3_a_mutex) != 0) {
            high_err = 14;
            break;
        }
        held = 0;

        if (i < (u32)RT_CHAIN3_ROUNDS) {
            brc = rt_c3_wait_seq(&c3_a_ready_seq, i + 1u);
            if (brc < 0) { high_err = 15; break; }
            brc = rt_c3_wait_seq(&c3_b_ready_seq, i + 1u);
            if (brc < 0) { high_err = 16; break; }
        }
    }

    if (held) (void)rt_mutex_unlock(&c3_a_mutex);
    while (!(c3_low_done && c3_med_done && c3_c_done)) {
        brc = task_block_until(rt_c3_all_done_ok, 0);
        if (brc < 0) break;
    }

    rt_mutex_stats(&c3_a_mutex, &a_locks, &a_waits, &a_boosts, &a_restores);
    rt_mutex_stats(&c3_b_mutex, &b_locks, &b_waits, &b_boosts, &b_restores);
    rt_mutex_stats(&c3_c_mutex, &c_locks, &c_waits, &c_boosts, &c_restores);

    out("CHAIN3 chain=");
    out_u32(RT_CHAIN3_CHAIN);
    out(" rounds=");
    out_u32(RT_CHAIN3_ROUNDS);
    out(" done=");
    out_u32(c3_low_done && c3_med_done && c3_c_done);
    out(" err=");
    out_u32(high_err * 10000u + c3_low_err * 1000u +
            c3_med_err * 100u + c3_c_err * 10u + c3_obs_err);
    out(" high_err=");
    out_u32(high_err);
    out(" low_err=");
    out_u32(c3_low_err);
    out(" med_err=");
    out_u32(c3_med_err);
    out(" c_err=");
    out_u32(c3_c_err);
    out(" obs_err=");
    out_u32(c3_obs_err);
    out(" a_locks=");
    out_u32(a_locks);
    out(" b_locks=");
    out_u32(b_locks);
    out(" c_locks=");
    out_u32(c_locks);
    out(" a_waits=");
    out_u32(a_waits);
    out(" b_waits=");
    out_u32(b_waits);
    out(" c_waits=");
    out_u32(c_waits);
    out(" a_boost=");
    out_u32(a_boosts);
    out(" b_boost=");
    out_u32(b_boosts);
    out(" c_boost=");
    out_u32(c_boosts);
    out(" a_restore=");
    out_u32(a_restores);
    out(" b_restore=");
    out_u32(b_restores);
    out(" c_restore=");
    out_u32(c_restores);
    out(" low_p=");
    out_u32(c3_low_p);
    out(" med_p=");
    out_u32(c3_med_p);
    out(" c_p=");
    out_u32(c3_c_p);
    out(" low_after=");
    out_u32(c3_low_after);
    out(" med_after=");
    out_u32(c3_med_after);
    out(" c_after=");
    out_u32(c3_c_after);
    out(" high_p=");
    out_u32((u32)task_priority_get(0));
    out(" a_depth=");
    out_u32(c3_a_depth);
    out(" b_depth=");
    out_u32(c3_b_depth);
    out(" c_depth=");
    out_u32(c3_c_depth);
    out(" low_rounds=");
    out_u32(c3_low_rounds);
    out(" med_rounds=");
    out_u32(c3_med_rounds);
    out(" c_rounds=");
    out_u32(c3_c_rounds);
    out(" wait_us=");
    out_u32(rt_cycles_to_us(wait_cycles));
    out("\n");
}
#endif

#if RT_HOLD3
/*
 * P13.14：单任务三层持锁边界。拿 A/B/C 后 depth=3；第 4 把 D 必须失败；
 * 非栈顶解锁 A 必须失败；按 C/B/A 释放后 depth=0。
 */
static void rt_hold3_run(void)
{
    struct rt_mutex hold3_a;
    struct rt_mutex hold3_b;
    struct rt_mutex hold3_c;
    struct rt_mutex hold3_d;
    u32 depth = 0;
    u32 after = 0;
    u32 err = 0;
    int fourth = 0;
    int bad_unlock = 0;

    rt_mutex_init(&hold3_a, 0, RT_MUTEX_NO_CEILING);
    rt_mutex_init(&hold3_b, 0, RT_MUTEX_NO_CEILING);
    rt_mutex_init(&hold3_c, 0, RT_MUTEX_NO_CEILING);
    rt_mutex_init(&hold3_d, 0, RT_MUTEX_NO_CEILING);

    if (rt_mutex_lock(&hold3_a) != 0) err++;
    if (rt_mutex_lock(&hold3_b) != 0) err++;
    if (rt_mutex_lock(&hold3_c) != 0) err++;
    depth = (u32)task_rt_mutex_held_depth(task_current());
    fourth = rt_mutex_lock(&hold3_d);
    bad_unlock = rt_mutex_unlock(&hold3_a);
    if (rt_mutex_unlock(&hold3_c) != 0) err++;
    if (rt_mutex_unlock(&hold3_b) != 0) err++;
    if (rt_mutex_unlock(&hold3_a) != 0) err++;
    after = (u32)task_rt_mutex_held_depth(task_current());

    out("HOLD3 locks=3 depth=");
    out_u32(depth);
    out(" fourth=");
    out_i32(fourth);
    out(" bad_unlock=");
    out_i32(bad_unlock);
    out(" after=");
    out_u32(after);
    out(" err=");
    out_u32(err);
    out("\n");
}
#endif

#if RT_PI_CHAIN
/*
 * P13.7 链式夹具：
 *   pimed(RT2) 拿 B 后阻塞在 chain_go；
 *   pilow(RT3) 拿 A 后阻塞在 B；
 *   pburn(RT1) CPU-bound，干扰 pimed；
 *   pchainhi(RT0) 等 A。
 * 开启 chain 时，pchainhi -> pilow(A) -> pimed(B) 传播，pimed 先跑；
 * 关闭 chain 时只提升 pilow，pburn 先跑满 3 tick。
 */
static struct rt_mutex chain_a_mutex;
static struct rt_mutex chain_b_mutex;
static struct task_struct *chain_low_task;
static struct task_struct *chain_med_task;
static struct task_struct *chain_burn_task;
static struct task_struct *chain_high_task;

static volatile u32 chain_go;
static volatile u32 chain_high_go;
static volatile u32 chain_burn_stop;
static volatile u32 chain_a_locked;
static volatile u32 chain_b_locked;
static volatile u32 chain_low_attempt;
static volatile u32 chain_burn_ticks;
static volatile u32 chain_med_run_p;
static volatile u32 chain_low_run_p;
static volatile u32 chain_med_p_after;
static volatile u32 chain_low_p_after;
static volatile u32 chain_high_done;
static u32 chain_wait_cycles;
static int chain_rc;
static int chain_high_rc;

static void rt_chain_med(void)
{
    u32 start;

    if (rt_mutex_lock(&chain_b_mutex) != 0) {
        chain_b_locked = 2;
        for (;;) task_block();
    }
    chain_b_locked = 1;
    while (!chain_go) task_block();

    chain_med_run_p = (u32)task_priority_get(0);
    start = tsc_read32();
    rt_work(start, cycles_per_us * 1500u);
    (void)rt_mutex_unlock(&chain_b_mutex);
    chain_med_p_after = (u32)task_priority_get(0);
    for (;;) task_block();
}

static void rt_chain_low(void)
{
    u32 start;

    if (rt_mutex_lock(&chain_a_mutex) != 0) {
        chain_a_locked = 2;
        for (;;) task_block();
    }
    chain_a_locked = 1;
    chain_low_attempt = 1;

    if (rt_mutex_lock(&chain_b_mutex) != 0) {
        chain_b_locked = 3;
        for (;;) task_block();
    }
    chain_low_run_p = (u32)task_priority_get(0);
    start = tsc_read32();
    rt_work(start, cycles_per_us * 1500u);
    (void)rt_mutex_unlock(&chain_b_mutex);
    (void)rt_mutex_unlock(&chain_a_mutex);
    chain_low_p_after = (u32)task_priority_get(0);
    for (;;) task_block();
}

static void rt_chain_burn(void)
{
    u32 start = task_tick_total();

    while (!chain_burn_stop && task_tick_total() - start < 3u)
        __asm__ __volatile__("pause");
    chain_burn_ticks = task_tick_total() - start;
    for (;;) task_block();
}

static void rt_chain_high(void)
{
    u32 start;

    while (!chain_high_go) task_block();
    start = tsc_read32();
    chain_rc = rt_mutex_lock(&chain_a_mutex);
    chain_wait_cycles = tsc_read32() - start;
    if (chain_rc == 0)
        chain_high_rc = rt_mutex_unlock(&chain_a_mutex);
    chain_high_done = 1;
    for (;;) task_block();
}

static void rt_pi_chain_run(void)
{
    u32 i;
    u32 a_locks, a_waits, a_boosts, a_restores;
    u32 b_locks, b_waits, b_boosts, b_restores;
    const char *cr;
    u32 med_pid;
    u32 med_stack, low_stack, high_stack, burn_stack;

    med_stack = kernel_stack_alloc();
    low_stack = kernel_stack_alloc();
    high_stack = kernel_stack_alloc();
    burn_stack = kernel_stack_alloc();
    if (!med_stack || !low_stack || !high_stack || !burn_stack) {
        out("PI_CHAIN_STAT stack=0\n");
        return;
    }

    rt_mutex_init(&chain_a_mutex, 1, RT_MUTEX_NO_CEILING);
    rt_mutex_init(&chain_b_mutex, 1, RT_MUTEX_NO_CEILING);
    rt_mutex_set_chain(&chain_a_mutex, RT_PI_CHAIN_ENABLE);
    rt_mutex_set_chain(&chain_b_mutex, RT_PI_CHAIN_ENABLE);

    chain_go = 0;
    chain_high_go = 0;
    chain_burn_stop = 0;
    chain_a_locked = 0;
    chain_b_locked = 0;
    chain_low_attempt = 0;
    chain_burn_ticks = 0;
    chain_med_run_p = 9;
    chain_low_run_p = 9;
    chain_med_p_after = 9;
    chain_low_p_after = 9;
    chain_high_done = 0;
    chain_rc = 0;
    chain_high_rc = 0;

    cr = task_create(2, "pimed", rt_chain_med, med_stack,
                     &chain_med_task);
    if (cr) {
        out("PI_CHAIN_STAT create_med=");
        out(cr);
        out("\n");
        return;
    }
    task_set_rt(chain_med_task);
    med_pid = task_pid_of(chain_med_task);
    (void)task_sleep_ticks(2);
    out("PI_CHAIN_STEP b_locked=");
    out_u32(chain_b_locked);
    out("\n");
    if (chain_b_locked != 1) {
        out("PI_CHAIN_STAT b_lock=0\n");
        return;
    }

    cr = task_create(3, "pilow", rt_chain_low, low_stack,
                     &chain_low_task);
    if (cr) {
        out("PI_CHAIN_STAT create_low=");
        out(cr);
        out("\n");
        return;
    }
    task_set_rt(chain_low_task);
    (void)task_sleep_ticks(2);
    out("PI_CHAIN_STEP a_locked=");
    out_u32(chain_a_locked);
    out(" low_attempt=");
    out_u32(chain_low_attempt);
    out("\n");
    if (chain_a_locked != 1 || chain_low_attempt != 1) {
        out("PI_CHAIN_STAT a_lock=0\n");
        return;
    }

    cr = task_create(0, "pchainhi", rt_chain_high, high_stack,
                     &chain_high_task);
    if (cr) {
        out("PI_CHAIN_STAT create_high=");
        out(cr);
        out("\n");
        return;
    }
    task_set_rt(chain_high_task);
    (void)task_sleep_ticks(1);

    cr = task_create(1, "pburn", rt_chain_burn, burn_stack,
                     &chain_burn_task);
    if (cr) {
        out("PI_CHAIN_STAT create_burn=");
        out(cr);
        out("\n");
        return;
    }
    task_set_rt(chain_burn_task);
    (void)task_sleep_ticks(1);

    /* pchainhi 已就绪但尚未放行；先让 pburn 占住 1 tick。 */
    chain_go = 1;
    (void)task_wake(med_pid);
    chain_high_go = 1;
    (void)task_wake(task_pid_of(chain_high_task));
    for (i = 0; i < 40u && !chain_high_done; i++)
        (void)task_sleep_ticks(1);
    chain_burn_stop = 1;

    rt_mutex_stats(&chain_a_mutex, &a_locks, &a_waits, &a_boosts, &a_restores);
    rt_mutex_stats(&chain_b_mutex, &b_locks, &b_waits, &b_boosts, &b_restores);
    out("PI_CHAIN_STAT chain=");
    out_u32(RT_PI_CHAIN_ENABLE);
    out(" rc=");
    out_u32(chain_rc < 0 ? (u32)(-chain_rc) : 0u);
    out(" high_rc=");
    out_u32(chain_high_rc < 0 ? (u32)(-chain_high_rc) : 0u);
    out(" done=");
    out_u32(chain_high_done);
    out(" wait_us=");
    out_u32(rt_cycles_to_us(chain_wait_cycles));
    out(" burn_ticks=");
    out_u32(chain_burn_ticks);
    out(" med_p=");
    out_u32(chain_med_run_p);
    out(" low_p=");
    out_u32(chain_low_run_p);
    out(" med_after=");
    out_u32(chain_med_p_after);
    out(" low_after=");
    out_u32(chain_low_p_after);
    out(" a_locks=");
    out_u32(a_locks);
    out(" b_locks=");
    out_u32(b_locks);
    out(" a_waits=");
    out_u32(a_waits);
    out(" b_waits=");
    out_u32(b_waits);
    out(" a_boost=");
    out_u32(a_boosts);
    out(" b_boost=");
    out_u32(b_boosts);
    out(" a_restore=");
    out_u32(a_restores);
    out(" b_restore=");
    out_u32(b_restores);
    out("\n");
}
#endif

static void rt_report(void)
{
    u32 i, j, v, n, p99;
    u32 switches = task_switch_total();

#if RT_QUEUE_TEST
    rt_fifo_ok = (rt_fifo_a_ord == 1u && rt_fifo_b_ord == 2u) ? 1u : 0u;
#endif

    for (i = 1; i < lat_count; i++) {
        v = rt_lat_us[i];
        j = i;
        while (j > 0 && rt_lat_us[j - 1] > v) {
            rt_lat_us[j] = rt_lat_us[j - 1];
            j--;
        }
        rt_lat_us[j] = (u16)v;
    }

    n = lat_count;
    if (!n) {
        p99 = 0;
    } else {
        u32 idx = (n * 99u) / 100u;
        if (idx >= n) idx = n - 1u;
        p99 = rt_lat_us[idx] * 10u;
    }

    out("RT_STAT bg=");
    out_u32(RT_BG_TASKS);
    out(" periods=");
    out_u32(RT_PERIODS);
    out(" lat_n=");
    out_u32(n);
    out(" lat_max_us=");
    out_u32(rt_cycles_to_us(lat_max_cycles));
    out(" lat_p99_us=");
    out_u32(p99);
    out(" jitter_max_us=");
    out_u32(rt_cycles_to_us(jitter_max_cycles));
    out(" exec_max_us=");
    out_u32(rt_cycles_to_us(exec_max_cycles));
    out(" miss=");
    out_u32(deadline_miss);
    out(" exec_wall_over=");
    out_u32(exec_wall_over);
    out(" budget_overrun=");
    out_u32(task_rt_budget_overrun_total());
    out(" throttle=");
    out_u32(task_rt_budget_throttle_total());
    out(" servo=");
    out_u32(interrupt_rt_servo_total());
    out(" hard=");
    out_u32(interrupt_rt_hard_total());
    out(" preempt=");
    out_u32(task_rt_budget_preempt_total());
    out(" armn=");
    out_u32(interrupt_rt_arm_total());
    out(" gap_us=");
    out_u32(interrupt_rt_gap_max_cycles() / (cycles_per_us ? cycles_per_us : 1u));
    out(" fgap_us=");
    out_u32(interrupt_rt_first_gap_cycles() / (cycles_per_us ? cycles_per_us : 1u));
    out(" cut_us=");
    out_u32(interrupt_rt_cut_cycles() / (cycles_per_us ? cycles_per_us : 1u));
    out(" cut_n=");
    out_u32(cut_jobs);
    out(" post_max_us=");
    out_u32(rt_cycles_to_us(post_cut_max_cycles));
    out(" post_avg_us=");
    out_u32(cut_jobs ? post_cut_sum_us / cut_jobs : 0u);
    out(" after_max_us=");
    out_u32(rt_cycles_to_us(after_cut_max_cycles));
    out(" after_avg_us=");
    out_u32(cut_jobs ? after_cut_sum_us / cut_jobs : 0u);
    out(" early=");
    out_u32(interrupt_rt_early_total());
    out(" ifoff=");
    out_u32(interrupt_rt_if_off_total());
    out(" lapic=");
    out_u32(interrupt_rt_timer_is_lapic());
    out(" wake_miss=");
    out_u32(wake_miss);
    out(" sleep_fail=");
    out_u32(sleep_fail);
    out(" late=");
    out_u32(late_count);
    out(" wresched=");
    out_u32(task_wake_resched_total());
    out(" switches=");
    out_u32(switches);
    out(" qerr=");
    out_u32(task_rt_queue_audit());
#if RT_QUEUE_TEST
    out(" low_ticks=");
    out_u32(rt_low_ticks);
    out(" fifo=");
    out_u32(rt_fifo_ok);
    out(" fifo_a=");
    out_u32(rt_fifo_a_ord);
    out(" fifo_b=");
    out_u32(rt_fifo_b_ord);
#endif
    out(" pick_max=");
    out_u32(task_pick_cycles_max());
    out(" pick_avg=");
    out_u32(task_pick_cycles_avg());
    out(" pick_n=");
    out_u32(task_pick_cycles_count());
    out(" cyc_us=");
    out_u32(cycles_per_us);
    out(" calib=");
    out_u32(calib_ok);
    out("\n");
}

static void rt_control(void)
{
#if RT_BG_TASKS > 0
    static const char *const names[RT_MAX_BG] = {
        "rtbg0", "rtbg1", "rtbg2", "rtbg3",
        "rtbg4", "rtbg5", "rtbg6", "rtbg7",
        "rtbg8", "rtbg9", "rtbg10", "rtbg11"
    };
    u32 code_size = (u32)user_program_end - (u32)user_program_start;
#endif
    u32 period_ticks = rt_period_ticks();
    u32 period_cycles;
    u32 budget_cycles;
    u32 work_cycles;
    u32 deadline_cycles;
    u32 prev_start = 0;
    u32 prev_valid = 0;
    u32 i;

    process_cleanup();
    out("CTL_STEP cleanup\n");

#if RT_BG_TASKS > 0
    for (i = 0; i < RT_BG_TASKS; i++) {
        rt_bg[i] = process_create_user((int)(i & 3u), names[i],
                                       user_program_start, code_size,
                                       AEVUM_USER_STACK_TOP);
        if (!rt_bg[i]) {
            out("RT_STAT create_failed lane=");
            out_u32(i);
            out("\n");
            for (;;) (void)task_sleep_ticks(1000);
        }
        /* mode 7：ring3 只自增计数，不 yield，由 PIT 抢占。 */
        address_space_set_mode(process_space(rt_bg[i]), 7u);
    }
#endif

    rt_calibrate();
    out("CTL_STEP calibrated\n");
    if (calib_ok) (void)lapic_timer_recalibrate(cycles_per_us);
#if RT_PI_TEST
    rt_pi_run();
#endif
#if RT_PI_CHAIN
    rt_pi_chain_run();
#endif
#if RT_LOCK_STRESS
    rt_lock_stress_run();
#endif
#if RT_LOCK_CONTEND
    rt_lock_contend_run();
#endif
#if RT_LOCK_PRIO
    rt_lock_prio_run();
#endif
#if RT_CHAIN_STRESS
    rt_chain_stress_run();
#endif
#if RT_CHAIN3
    rt_chain3_run();
#endif
#if RT_HOLD3
    rt_hold3_run();
#endif
    period_cycles = cycles_per_us * RT_PERIOD_US;
    budget_cycles = cycles_per_us * RT_BUDGET_US;
    work_cycles = cycles_per_us * RT_WORK_US;
    deadline_cycles = cycles_per_us * RT_DEADLINE_US;
    if (!work_cycles) work_cycles = 1u;
    if (!budget_cycles) budget_cycles = 1u;

#if RT_BUDGET
    task_set_rt_budget(rt_control_task, budget_cycles, period_ticks);
#endif
    /* 选任务周期统计只覆盖正式周期，排除启动页和校准。 */
    task_pick_cycles_reset();

    out("RT_STAT start bg=");
    out_u32(RT_BG_TASKS);
    out(" hz=");
    out_u32(interrupt_tick_hz());
    out(" period_us=");
    out_u32(RT_PERIOD_US);
    out(" enforce=");
    out_u32(RT_BUDGET);
    out(" oneshot=");
    out_u32(RT_BUDGET_ONESHOT);
    out(" lapic=");
    out_u32(interrupt_rt_timer_is_lapic());
    out(" tmr_ticks_ms=");
    out_u32(interrupt_rt_ticks_per_ms());
    out(" budget_us=");
    out_u32(RT_BUDGET_US);
    out(" work_us=");
    out_u32(RT_WORK_US);
    out(" deadline_us=");
    out_u32(RT_DEADLINE_US);
    out(" periods=");
    out_u32(RT_PERIODS);
    out(" calib=");
    out_u32(calib_ok);
    out(" cyc_us=");
    out_u32(cycles_per_us);
    out(" one_ms_us=");
    out_u32(lapic_timer_test_1ms_cycles() / (cycles_per_us ? cycles_per_us : 1u));
    out("\n");

    for (i = 0; i < RT_PERIODS; i++) {
        u32 wake, start, end, latency, exec;
        u32 cut_before = interrupt_rt_hard_total();

        task_rt_probe_clear();
        if (task_sleep_ticks(period_ticks)) sleep_fail++;

        wake = task_rt_probe_wake_tsc();
        start = tsc_read32();

        if (wake) {
            u32 lat_units;
            latency = start - wake;
            if (latency > lat_max_cycles) lat_max_cycles = latency;
            /* 直方图/分位数组用 10us 为单位，u16 可覆盖 655ms。 */
            lat_units = rt_cycles_to_us(latency) / 10u;
            if (lat_units > 65535u) lat_units = 65535u;
            if (lat_count < RT_PERIODS) {
                rt_lat_us[lat_count] = (u16)lat_units;
                lat_count++;
            }
        } else {
            wake_miss++;
            latency = 0;
        }

        if (prev_valid && wake) {
            u32 delta = start - prev_start;
            u32 jitter = delta > period_cycles ?
                         delta - period_cycles : period_cycles - delta;
            if (jitter > jitter_max_cycles) jitter_max_cycles = jitter;
        }
        if (wake) {
            prev_start = start;
            prev_valid = 1;
        }

#if RT_BUDGET
        task_rt_budget_begin();
#if RT_BUDGET_ONESHOT
        /*
         * RT-2：把 100Hz 周期方波换成 2ms one-shot；预算 IRQ 处理完再装
         * 到下一个 10ms tick。rest_us 扣掉本次唤醒延迟，保持 tick 相位。
         */
        {
            u32 lat_us = wake ? rt_cycles_to_us(latency) : 0u;
            u32 rest_us = RT_PERIOD_US - RT_BUDGET_US;
            if (lat_us < rest_us) rest_us -= lat_us;
            else rest_us = 1000u;
            if (rest_us < 1000u) rest_us = 1000u;
            interrupt_arm_rt_budget(RT_BUDGET_US, rest_us);
        }
#endif
#endif

        rt_work(start, work_cycles);
        end = tsc_read32();
#if RT_BUDGET
        task_rt_budget_end();
#endif
        exec = end - start;
        if (exec > exec_max_cycles) exec_max_cycles = exec;
        if (interrupt_rt_hard_total() != cut_before) {
            u32 post = end - interrupt_rt_cut_tsc();
            u32 after = task_rt_budget_after_cut_cycles();
            u32 post_us = rt_cycles_to_us(post);
            u32 after_us = rt_cycles_to_us(after);

            cut_jobs++;
            post_cut_sum_us += post_us;
            if (post > post_cut_max_cycles) post_cut_max_cycles = post;
            after_cut_sum_us += after_us;
            if (after > after_cut_max_cycles) after_cut_max_cycles = after;
        }

        if (!wake) {
            deadline_miss++;
        } else if ((u32)(end - wake) > deadline_cycles) {
            deadline_miss++;
        }
        if (exec > budget_cycles) exec_wall_over++;
    }

    rt_report();
    process_stop_all();
    for (;;) (void)task_sleep_ticks(1000);
}

void rtbench_start(void)
{
    const char *rc;

    out("RT_BOOT P13.14\n");
    rc = task_create(3, "rtidle", rt_idle, AEVUM_STACK_IDLE, &rt_idle_task);
    if (rc) {
        out("RT_STAT task_create idle failed: ");
        out(rc);
        out("\n");
        for (;;) __asm__ __volatile__("cli; hlt");
    }
    task_set_idle_task(rt_idle_task);

    rc = task_create(0, "rtctl", rt_control, AEVUM_STACK_DUEL_A,
                     &rt_control_task);
    if (rc) {
        out("RT_STAT task_create control failed: ");
        out(rc);
        out("\n");
        for (;;) __asm__ __volatile__("cli; hlt");
    }

#if RT_QUEUE_TEST
    rc = task_create(1, "rtlow", rt_low, AEVUM_STACK_DUEL_B,
                     &rt_low_task);
    if (rc) {
        out("RT_STAT task_create low failed: ");
        out(rc);
        out("\n");
        for (;;) __asm__ __volatile__("cli; hlt");
    }
    task_set_rt(rt_low_task);

    rc = task_create(1, "rtfifoA", rt_fifo_a, AEVUM_STACK_PROBE,
                     &rt_fifo_a_task);
    if (rc) {
        out("RT_STAT task_create fifoA failed: ");
        out(rc);
        out("\n");
        for (;;) __asm__ __volatile__("cli; hlt");
    }
    task_set_rt(rt_fifo_a_task);

    rc = task_create(1, "rtfifoB", rt_fifo_b, AEVUM_STACK_P1,
                     &rt_fifo_b_task);
    if (rc) {
        out("RT_STAT task_create fifoB failed: ");
        out(rc);
        out("\n");
        for (;;) __asm__ __volatile__("cli; hlt");
    }
    task_set_rt(rt_fifo_b_task);
#endif

    task_rt_probe_set(rt_control_task);
    task_set_rt(rt_control_task);
    task_start(rt_control_task);
}

#endif
