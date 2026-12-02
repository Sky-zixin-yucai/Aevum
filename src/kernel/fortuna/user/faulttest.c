#include "user/lib.h"

#define FAULT_ADDR 0x81006000u

static void fail(const char *why)
{
    user_puts("faulttest: FAIL ");
    user_puts(why);
    user_puts("\n");
    user_exit(1);
    for (;;)
        ;
}

static void on_segv(long sig, struct user_sigframe *frame)
{
    (void)frame;
    if (sig != SIGSEGV)
        fail("handler sig");
    user_puts("faulttest: handler\n");
    user_exit(77);
    for (;;)
        ;
}

static void touch_bad_page(void)
{
    volatile u32 *p = (volatile u32 *)FAULT_ADDR;

    (void)*p;
}

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    long pid;
    u32 code = 0;

    user_puts("faulttest: start\n");

    pid = user_fork();
    if (pid < 0)
        fail("default fork");
    if (pid == 0) {
        touch_bad_page();
        user_puts("faulttest: default survived\n");
        user_exit(1);
        for (;;)
            ;
    }
    if (user_wait(pid, (long *)&code) != pid)
        fail("default wait");
    if ((code & 0x80000000u) == 0 ||
        (code & 0x7fffffffu) != SIGSEGV)
        fail("default code");
    user_puts("faulttest: default sig 11 PASS\n");

    if (user_sigaction(SIGSEGV, on_segv) != 0)
        fail("sigaction");

    code = 0;
    pid = user_fork();
    if (pid < 0)
        fail("handler fork");
    if (pid == 0) {
        touch_bad_page();
        user_puts("faulttest: handler survived\n");
        user_exit(1);
        for (;;)
            ;
    }
    if (user_wait(pid, (long *)&code) != pid)
        fail("handler wait");
    if (code != 77u)
        fail("handler code");
    user_puts("faulttest: handler code 77 PASS\n");

    user_puts("faulttest: PASS\n");
    user_exit(0);
    for (;;)
        ;
}
