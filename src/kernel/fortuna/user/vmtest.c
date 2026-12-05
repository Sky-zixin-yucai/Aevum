#include "user/lib.h"

/*
 * 虚拟内存自检：0x81008000 起 16 MiB 都是许给分片机的空间，物理页只在
 * 访问时从分片机存储领。这里验证四件事——写入被兑现、跨 4 MiB 窗口仍被
 * 兑现、fork 之后同一 VA 是两个独立分片机、虚拟内存之外仍然是故障。
 */

#define HEAP_LOW 0x81100000u    /* 窗口 0 的堆段 */
#define HEAP_CROSS 0x81400000u  /* 窗口 1 的第一页，验跨窗口 */
#define HEAP_TOP 0x81fff000u    /* 最后一个窗口的最后一页 */
#define HEAP_OUTSIDE 0x83000000u

static void fail(const char *why)
{
    user_puts("vmtest: FAIL ");
    user_puts(why);
    user_puts("\n");
    user_exit(1);
    for (;;)
        ;
}

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    volatile u32 *low = (volatile u32 *)HEAP_LOW;
    volatile u32 *cross = (volatile u32 *)HEAP_CROSS;
    volatile u32 *top = (volatile u32 *)HEAP_TOP;
    long pid;
    u32 code = 0;

    user_puts("vmtest: start\n");

    *low = 0xa5a5a5a5u;
    if (*low != 0xa5a5a5a5u)
        fail("promised low");
    user_puts("vmtest: promised low ok\n");

    *cross = 0x5a5a5a5au;
    if (*cross != 0x5a5a5a5au)
        fail("window cross");
    user_puts("vmtest: window cross ok\n");

    *top = 0x12345678u;
    if (*top != 0x12345678u)
        fail("last page");
    user_puts("vmtest: last page ok\n");

    /*
     * fork 之后同一个 VA 必须是两片不同的物理页：子进程读到父进程写进去
     * 的值，改自己的那份不能影响父进程。这是“按进程切分物理内存”的
     * 最小证据。
     */
    code = 0;
    pid = user_fork();
    if (pid < 0)
        fail("fork copy");
    if (pid == 0) {
        if (*low != 0xa5a5a5a5u)
            user_exit(2);
        *low = 0xdeadbeefu;
        if (*low != 0xdeadbeefu)
            user_exit(3);
        user_exit(0);
        for (;;)
            ;
    }
    if (user_wait(pid, (long *)&code) != pid)
        fail("wait copy");
    if (code != 0)
        fail("child copy");
    if (*low != 0xa5a5a5a5u)
        fail("isolation");
    user_puts("vmtest: fork copy isolated ok\n");

    /*
     * 虚拟内存有 16 MiB，分片机存储只有 4 MiB，其中 113 片已经被常驻的
     * 行为核进程占着。一路碰下去，碰空的那页必须变成故障，而不是从别处
     * 借内存或者假装成功。
     */
    code = 0;
    pid = user_fork();
    if (pid < 0)
        fail("fork oom");
    if (pid == 0) {
        volatile u32 *p = (volatile u32 *)HEAP_LOW;
        u32 i;

        /* 先兑现 400 页（1.6 MiB），证明池子真的能撑到这儿。 */
        for (i = 0; i < 400u; i++)
            p[i * 1024u] = i;
        user_puts("vmtest: 400 pages ok\n");
        for (; i < 1400u; i++)
            p[i * 1024u] = i;
        user_puts("vmtest: oom survived\n");
        user_exit(1);
        for (;;)
            ;
    }
    if (user_wait(pid, (long *)&code) != pid)
        fail("wait oom");
    if ((code & 0x80000000u) == 0 || (code & 0x7fffffffu) != SIGSEGV)
        fail("oom code");
    user_puts("vmtest: pool exhausted sig 11 PASS\n");

    code = 0;
    pid = user_fork();
    if (pid < 0)
        fail("fork");
    if (pid == 0) {
        volatile u32 *outside = (volatile u32 *)HEAP_OUTSIDE;

        (void)*outside;
        user_puts("vmtest: outside survived\n");
        user_exit(1);
        for (;;)
            ;
    }
    if (user_wait(pid, (long *)&code) != pid)
        fail("wait");
    if ((code & 0x80000000u) == 0 || (code & 0x7fffffffu) != SIGSEGV)
        fail("outside code");
    user_puts("vmtest: outside sig 11 PASS\n");

    user_puts("vmtest: PASS\n");
    user_exit(0);
    for (;;)
        ;
}
