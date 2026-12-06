#include "user/lib.h"

/*
 * I/O 型进程的响应和优先级的关系。
 *
 * 一个纯 CPU 子进程吃满窗口，另一个"间歇型"子进程每轮睡一拍再回来干活，
 * 后者代表 I/O 型的形状：大量短睡眠，每次醒来只干很少的活。窗口里它能凑够
 * 多少轮，直接反映它从睡着到被调度的等待有多长。
 *
 * 三组只改间歇型子进程的优先级，CPU 型子进程固定 16：
 *   ioprio 16：同权，醒来要排在 CPU 型后面
 *   ioprio 20：高两档，权重 32:16
 *   ioprio 23：最高，醒来就抢
 * 权重 1 << (priority >> 2)：16→16、20→32、23→32。
 */
#define WINDOW 400u
#define IO_SPIN 30000u

static void put_u32(u32 v)
{
    char buf[12];
    u32 n = 0;

    if (v == 0) {
        user_puts("0");
        return;
    }
    while (v != 0 && n < sizeof(buf)) {
        buf[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n != 0)
        user_write(&buf[--n], 1);
}

static void fail(const char *why)
{
    user_puts("mixexp: FAIL ");
    user_puts(why);
    user_puts("\n");
    user_exit(1);
    for (;;)
        ;
}

/* 一直算到 ticks 到达 deadline；acc 是 volatile，优化器删不掉。 */
static void busy_until(u32 deadline)
{
    volatile u32 acc = 0x9e3779b9u;
    u32 i;

    while ((u32)user_ticks() < deadline) {
        for (i = 0; i < 16384u; i++) {
            acc = acc * 1664525u + 1013904223u;
            acc ^= (u32)acc >> 13;
        }
    }
}

/* 每轮睡一拍再回来，记最坏的「睡着到被调度」间隔；回传轮数、CPU 拍、最坏间隔。 */
static void pulse_until(u32 deadline, long fd)
{
    u32 rounds = 0;
    u32 worst = 0;
    volatile u32 acc = 0x9e3779b9u;
    u32 v;
    u32 out[3];

    while ((u32)user_ticks() < deadline) {
        u32 t0 = (u32)user_ticks();
        u32 d;

        user_sleep(1);
        d = (u32)user_ticks() - t0;
        if (d > worst)
            worst = d;
        rounds++;
        for (v = 0; v < IO_SPIN; v++) {
            acc = acc * 1664525u + 1013904223u;
            acc ^= (u32)acc >> 13;
        }
    }
    out[0] = rounds;
    out[1] = (u32)user_proc_cpu_ticks(0);
    out[2] = worst;
    if (user_fd_write(fd, out, 12) != 12)
        user_exit(15);
}

static void measure(long prio_io)
{
    long pa[2];
    long pb[2];
    long pid_cpu;
    long pid_io;
    long code;
    u32 deadline;
    u32 cpu_ticks = 0;
    u32 io_out[3] = {0, 0, 0};

    if (user_pipe(pa) != 0 || user_pipe(pb) != 0)
        fail("pipe");
    deadline = (u32)user_ticks() + WINDOW;

    pid_cpu = user_fork();
    if (pid_cpu < 0)
        fail("fork cpu");
    if (pid_cpu == 0) {
        u32 mine;

        user_close(pa[0]);
        user_close(pb[0]);
        user_close(pb[1]);
        if (user_setpriority(0, 16) != 0)
            user_exit(11);
        busy_until(deadline);
        mine = (u32)user_proc_cpu_ticks(0);
        if (user_fd_write(pa[1], &mine, 4) != 4)
            user_exit(12);
        user_exit(0);
    }

    pid_io = user_fork();
    if (pid_io < 0)
        fail("fork io");
    if (pid_io == 0) {
        user_close(pb[0]);
        user_close(pa[0]);
        user_close(pa[1]);
        if (user_setpriority(0, prio_io) != 0)
            user_exit(13);
        pulse_until(deadline, pb[1]);
        user_exit(0);
    }

    user_close(pa[1]);
    user_close(pb[1]);
    if (user_fd_read(pa[0], &cpu_ticks, 4) != 4)
        fail("read cpu");
    if (user_fd_read(pb[0], io_out, 12) != 12)
        fail("read io");
    user_close(pa[0]);
    user_close(pb[0]);
    if (user_wait(pid_cpu, &code) != pid_cpu || code != 0)
        fail("wait cpu");
    if (user_wait(pid_io, &code) != pid_io || code != 0)
        fail("wait io");

    user_puts("mixexp: ioprio ");
    put_u32((u32)prio_io);
    user_puts(" cpu ");
    put_u32(cpu_ticks);
    user_puts(" io cpu ");
    put_u32(io_out[1]);
    user_puts(" rounds ");
    put_u32(io_out[0]);
    user_puts(" worst wait ");
    put_u32(io_out[2]);
    user_puts("\n");
}

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    measure(0);
    measure(16);
    measure(20);
    measure(23);
    user_puts("mixexp: done\n");
    user_exit(0);
    for (;;)
        ;
}
