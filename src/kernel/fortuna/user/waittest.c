#include "user/lib.h"

/*
 * 验证管道读的事件唤醒：读端先阻塞，写端每 10 拍写一个字节。
 * 若唤醒靠事件，每次读只阻塞一次；若靠 20 拍兜底，读端会先超时重试。
 * 两个计数由 SYS_SCHED_WAIT_STATS 在测试前后各取一次，用差值判断。
 */
#define WAIT_ROUNDS 24u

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
    user_close(pfd[1]);
    if (user_wait(pid, &code) != pid)
        fail("wait");
    if (code != 0)
        fail("child code");

    if (user_sched_wait_stats(after) != 0)
        fail("stats2");

    user_puts("waittest: rounds ");
    put_u32(WAIT_ROUNDS);
    user_puts(" event ");
    put_u32(after[0] - base[0]);
    user_puts(" timeout ");
    put_u32(after[1] - base[1]);
    user_puts("\n");
    user_exit(0);
    for (;;)
        ;
}
