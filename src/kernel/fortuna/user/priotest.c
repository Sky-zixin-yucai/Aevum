#include "user/lib.h"

/*
 * 优先级 syscall 的边界验收：
 *   1. get/set 往返，0 与 23 两个端点；
 *   2. 24 是 RT 起点，用户态必须被拒；255 和 256 用来卡「先转 u8 再判界」
 *      的截断错误；
 *   3. 不存在的 pid 读写都失败；
 *   4. fork 继承父线程当前优先级；
 *   5. 子能改自己，父能改自己的直接子进程。
 * 重排队的正确性不在这里断言，靠跑完之后系统还能正常调度来体现。
 */
#define PRIO_MAX 23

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
    user_puts("priotest: FAIL ");
    user_puts(why);
    user_puts("\n");
    user_exit(1);
    for (;;)
        ;
}

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    long base;
    long pid;
    long code;

    base = user_getpriority(0);
    if (base < 0 || base > PRIO_MAX)
        fail("base");
    user_puts("priotest: base ");
    put_u32((u32)base);
    user_puts("\n");

    if (user_setpriority(0, 23) != 0 || user_getpriority(0) != 23)
        fail("set23");
    if (user_setpriority(0, 0) != 0 || user_getpriority(0) != 0)
        fail("set0");
    user_puts("priotest: roundtrip 23/0 ok\n");

    if (user_setpriority(0, 24) != -1)
        fail("reject24");
    if (user_setpriority(0, 255) != -1)
        fail("reject255");
    if (user_setpriority(0, 256) != -1)
        fail("reject256");
    user_puts("priotest: reject 24/255/256 ok\n");

    if (user_getpriority(99) != -1 || user_setpriority(99, 10) != -1)
        fail("foreign pid");
    user_puts("priotest: foreign pid ok\n");

    if (user_setpriority(0, base) != 0 || user_getpriority(0) != base)
        fail("restore");

    /* fork 继承：父改成 12 之后再 fork，子读到的应该是 12。 */
    if (user_setpriority(0, 12) != 0)
        fail("set12");
    pid = user_fork();
    if (pid < 0)
        fail("fork");
    if (pid == 0)
        user_exit(user_getpriority(0) == 12 ? 0 : 1);
    if (user_wait(pid, &code) != pid || code != 0)
        fail("inherit");
    user_puts("priotest: inherit 12 ok\n");

    /* 子先把自己改到 5，睡够 40 拍让父把它改到 16，醒来复查。 */
    pid = user_fork();
    if (pid < 0)
        fail("fork2");
    if (pid == 0) {
        if (user_setpriority(0, 5) != 0 || user_getpriority(0) != 5)
            user_exit(2);
        user_sleep(40);
        user_exit(user_getpriority(0) == 16 ? 0 : 3);
    }
    user_sleep(10);
    if (user_setpriority(pid, 16) != 0)
        fail("parent set child");
    if (user_wait(pid, &code) != pid)
        fail("wait2");
    if (code == 2)
        fail("child self");
    if (code != 0)
        fail("child parent set");
    user_puts("priotest: child self 5, parent set 16 ok\n");

    user_puts("priotest: PASS\n");
    user_exit(0);
    for (;;)
        ;
}
