#include "user/lib.h"

static void fail(const char *why)
{
    user_puts("suspendtest: FAIL ");
    user_puts(why);
    user_puts("\n");
    user_exit(1);
    for (;;)
        ;
}

static void on_sigint(long sig, struct user_sigframe *frame)
{
    volatile u32 *calls = (volatile u32 *)frame->regs[7];

    if (sig != SIGINT)
        fail("handler sig");
    (*calls)++;
    (void)user_sigreturn(frame);
    for (;;)
        ;
}

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    long pid = user_fork();
    long code = -1;

    if (pid < 0)
        fail("fork");
    if (pid == 0) {
        volatile u32 calls = 0;
        u32 old = 0;
        u32 mask = 0;

        if (user_sigaction(SIGINT, on_sigint) != 0)
            fail("child sigaction int");
        if (user_sigaction(SIGTERM, (user_sighandler)SIG_IGN) != 0)
            fail("child sigaction term");
        if (user_sigprocmask(SIG_BLOCK, 1u << (SIGTERM - 1u), &old) != 0)
            fail("child block term");
        if (old != 0)
            fail("child old mask");
        __asm__ volatile("mv s0, %0" : : "r"((unsigned long)&calls));
        if (user_sigsuspend(0) != -1)
            fail("child suspend return");
        if (calls != 1)
            fail("child handler calls");
        if (user_sig_last() != SIGINT)
            fail("child last sig");
        if (user_sig_pending() != 0)
            fail("child pending");
        if (user_sigprocmask(SIG_BLOCK, 0, &mask) != 0)
            fail("child read mask");
        if (mask != (1u << (SIGTERM - 1u)))
            fail("child restore mask");
        user_exit(0);
        for (;;)
            ;
    }
    user_sleep(20);
    if (user_kill(pid, SIGTERM) != 0)
        fail("kill term");
    if (user_kill(pid, SIGINT) != 0)
        fail("kill int");
    if (user_wait(pid, &code) != pid)
        fail("wait");
    if (code != 0)
        fail("child code");
    user_puts("suspendtest: PASS\n");
    user_exit(0);
    for (;;)
        ;
}
