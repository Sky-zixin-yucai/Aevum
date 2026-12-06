#include "user/lib.h"

/*
 * 两段验证管道的事件唤醒：
 *   1) 读端先阻塞，写端每 10 拍写一字节。10 拍 < 兜底 20 拍，
 *      这段时间内读端只可能被写者唤醒。
 *   2) 写端先写满 64 字节再阻塞，读端睡 30 拍后才开始消费；
 *      写端只能靠“读走腾出空位”的唤醒继续。
 * 两个计数由 SYS_SCHED_WAIT_STATS 分段取差值，兜底为 0 才算对。
 */
#define WAIT_ROUNDS 24u
#define BULK_TOTAL 96u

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
    user_puts("waittest: FAIL ");
    user_puts(why);
    user_puts("\n");
    user_exit(1);
    for (;;)
        ;
}

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    long pfd[2];
    u32 base[2];
    u32 mid[2];
    u32 after[2];
    long pid;
    long code = 0;
    u32 i;

    if (user_sched_wait_stats(base) != 0)
        fail("stats");
    if (user_pipe(pfd) != 0)
        fail("pipe");

    pid = user_fork();
    if (pid < 0)
        fail("fork");

    if (pid == 0) {
        if (user_close(pfd[1]) != 0)
            user_exit(2);
        for (i = 0; i < WAIT_ROUNDS; i++) {
            char c = 0;

            if (user_fd_read(pfd[0], &c, 1) != 1)
                user_exit(3);
        }
        user_close(pfd[0]);
        user_exit(0);
    }

    if (user_close(pfd[0]) != 0)
        fail("close read");
    for (i = 0; i < WAIT_ROUNDS; i++) {
        char c = 'a';

        /* 10 拍 < 兜底 20 拍：这段时间里读端只可能被写者唤醒。 */
        user_sleep(10);
        if (user_fd_write(pfd[1], &c, 1) != 1)
            fail("write");
    }
    /* 等子进程读完最后一字节退出，再关写端，免得 close 的唤醒也算进差值。 */
    user_sleep(2);
    if (user_wait(pid, &code) != pid)
        fail("wait");
    if (code != 0)
        fail("child code");
    user_close(pfd[1]);

    if (user_sched_wait_stats(mid) != 0)
        fail("stats2");

    /* 第二段：写端阻塞。 */
    if (user_pipe(pfd) != 0)
        fail("pipe2");
    pid = user_fork();
    if (pid < 0)
        fail("fork2");

    if (pid == 0) {
        char tmp[32];
        u32 got = 0;

        if (user_close(pfd[1]) != 0)
            user_exit(5);
        /* 先睡 10 拍（< 兜底 20 拍），让父写满 64 字节后挂在 WRITE 上，
         * 且保证它只能被"读走腾位"唤醒，而不是被兜底超时放行。 */
        user_sleep(10);
        while (got < BULK_TOTAL) {
            long r = user_fd_read(pfd[0], tmp, sizeof(tmp));

            if (r <= 0)
                user_exit(6);
            got += (u32)r;
        }
        user_close(pfd[0]);
        user_exit(0);
    }

    if (user_close(pfd[0]) != 0)
        fail("close read2");
    {
        char buf[BULK_TOTAL];

        for (i = 0; i < BULK_TOTAL; i++)
            buf[i] = (char)('a' + (i % 26u));
        i = 0;
        while (i < BULK_TOTAL) {
            long w = user_fd_write(pfd[1], buf + i, BULK_TOTAL - i);

            if (w <= 0)
                fail("write2");
            i += (u32)w;
        }
    }
    user_close(pfd[1]);
    if (user_wait(pid, &code) != pid)
        fail("wait2");
    if (code != 0)
        fail("child code2");

    if (user_sched_wait_stats(after) != 0)
        fail("stats3");

    user_puts("waittest: read event ");
    put_u32(mid[0] - base[0]);
    user_puts(" timeout ");
    put_u32(mid[1] - base[1]);
    user_puts(" write event ");
    put_u32(after[0] - mid[0]);
    user_puts(" timeout ");
    put_u32(after[1] - mid[1]);
    user_puts("\n");
    user_exit(0);
    for (;;)
        ;
}
