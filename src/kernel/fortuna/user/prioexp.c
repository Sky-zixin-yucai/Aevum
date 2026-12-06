#include "user/lib.h"

/*
 * 用每进程 CPU 拍数验证 fair 的权重。
 *
 * 两个纯 CPU 子进程在同一段绝对 tick 窗口里竞争，各自统计自己累计跑了多少
 * 拍（SYS_PROC_CPU_TICKS），份额 = A / (A + B)。窗口内只有一个人在跑，所以
 * 两者相加应该接近窗口长度，份额可以直接和权重比对照。
 *
 * 权重是 1 << (priority >> 2)，即 16→16、8→4、0→1，所以：
 *   16 vs 16 → 16:16 → 50.0%
 *    8 vs 16 →  4:16 → 20.0%
 *    0 vs 16 →  1:16 →  5.9%
 * 三组分别对应差 0 档、差 2 档、差 4 档，中间不掺别的档位。
 */
#define WINDOW 400u
#define INNER 16384u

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

/* x10 是千分数，打印成一位小数的百分比。 */
static void put_pct(u32 x10)
{
    put_u32(x10 / 10u);
    user_puts(".");
    put_u32(x10 % 10u);
    user_puts("%");
}

static void fail(const char *why)
{
    user_puts("prioexp: FAIL ");
    user_puts(why);
    user_puts("\n");
    user_exit(1);
    for (;;)
        ;
}

/* 调度计数：真切换 / fair 之间换人 / 片耗尽，三次实验的整体量。 */
static void put_stats(void)
{
    user_puts("prioexp: switches ");
    put_u32((u32)user_sched_stats(0));
    user_puts(" fair ");
    put_u32((u32)user_sched_stats(1));
    user_puts(" slices ");
    put_u32((u32)user_sched_stats(2));
    user_puts("\n");
}

/* 一直算到 ticks 到达 deadline；内层够长，超期不会超过一拍的零头。 */
static void busy_until(u32 deadline)
{
    u32 acc = 0x9e3779b9u;
    u32 i;

    while ((u32)user_ticks() < deadline) {
        for (i = 0; i < INNER; i++) {
            acc = acc * 1664525u + 1013904223u;
            acc ^= acc >> 13;
        }
    }
    /* 结果只能烂在寄存器里，否则优化器会把整个循环删干净。 */
    __asm__ volatile("" : : "r"(acc) : "memory");
}

static void measure(long prio_a, long prio_b)
{
    long pa[2];
    long pb[2];
    long pid_a;
    long pid_b;
    long code;
    u32 deadline;
    u32 ra = 0;
    u32 rb = 0;
    u32 total;
    u32 share;

    if (user_pipe(pa) != 0 || user_pipe(pb) != 0)
        fail("pipe");
    deadline = (u32)user_ticks() + WINDOW;

    pid_a = user_fork();
    if (pid_a < 0)
        fail("fork a");
    if (pid_a == 0) {
        u32 mine;

        user_close(pa[0]);
        user_close(pb[0]);
        user_close(pb[1]);
        if (user_setpriority(0, prio_a) != 0)
            user_exit(11);
        busy_until(deadline);
        mine = (u32)user_proc_cpu_ticks(0);
        if (user_fd_write(pa[1], &mine, 4) != 4)
            user_exit(12);
        user_exit(0);
    }

    pid_b = user_fork();
    if (pid_b < 0)
        fail("fork b");
    if (pid_b == 0) {
        u32 mine;

        user_close(pb[0]);
        user_close(pa[0]);
        user_close(pa[1]);
        if (user_setpriority(0, prio_b) != 0)
            user_exit(13);
        busy_until(deadline);
        mine = (u32)user_proc_cpu_ticks(0);
        if (user_fd_write(pb[1], &mine, 4) != 4)
            user_exit(14);
        user_exit(0);
    }

    user_close(pa[1]);
    user_close(pb[1]);
    if (user_fd_read(pa[0], &ra, 4) != 4)
        fail("read a");
    if (user_fd_read(pb[0], &rb, 4) != 4)
        fail("read b");
    user_close(pa[0]);
    user_close(pb[0]);
    if (user_wait(pid_a, &code) != pid_a)
        fail("wait a");
    if (code != 0)
        fail("exit a");
    if (user_wait(pid_b, &code) != pid_b)
        fail("wait b");
    if (code != 0)
        fail("exit b");

    total = ra + rb;
    share = total != 0 ? ra * 1000u / total : 0;

    user_puts("prioexp: ");
    put_u32((u32)prio_a);
    user_puts(" vs ");
    put_u32((u32)prio_b);
    user_puts(" cpu ");
    put_u32(ra);
    user_puts("/");
    put_u32(rb);
    user_puts(" sum ");
    put_u32(total);
    user_puts(" share ");
    put_pct(share);
    user_puts("\n");
}

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    put_stats();
    measure(16, 16);
    measure(8, 16);
    measure(0, 16);
    put_stats();
    user_puts("prioexp: done\n");
    user_exit(0);
    for (;;)
        ;
}
