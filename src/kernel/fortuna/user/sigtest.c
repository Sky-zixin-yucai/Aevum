#include "user/lib.h"

static void fail(const char *why)
{
    user_puts("sigtest: FAIL ");
    user_puts(why);
    user_puts("\n");
    user_exit(1);
    for (;;)
        ;
}

static void on_sigint(long sig, struct user_sigframe *frame)
{
    volatile u32 *calls = (volatile u32 *)frame->regs[7];

    (*calls)++;
    if (sig == SIGCHLD) {
        user_puts("sigtest: chld\n");
    } else if (sig == SIGINT) {
        if (*calls == 1) {
            if (user_kill(user_getpid(), SIGINT) != 0)
                fail("requeue");
            user_puts("sigtest: handler 1 queued\n");
        } else {
            user_puts("sigtest: handler 2\n");
        }
    } else {
        fail("handler sig");
    }
    (void)user_sigreturn(frame);
    for (;;)
        ;
}

static void on_block(long sig, struct user_sigframe *frame)
{
    if (sig != SIGINT)
        fail("block handler sig");
    user_puts("sigtest: block handler\n");
    (void)user_sigreturn(frame);
    for (;;)
        ;
}

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    volatile u32 calls = 0;
    u32 mask = 1u << (SIGINT - 1u);
    u32 old = 0;

    user_puts("sigtest: start\n");

    if (user_sigaction(SIGKILL, on_sigint) != -1)
        fail("sigkill accepted");
    if (user_sigaction(0, on_sigint) != -1)
        fail("sig 0 accepted");
    if (user_sigreturn(0) != -1)
        fail("sigreturn outside handler");

    if (user_sigaction(SIGTERM, (user_sighandler)SIG_IGN) != 0)
        fail("ignore action");
    if (user_kill(user_getpid(), SIGTERM) != 0)
        fail("ignore kill");
    if (user_sig_pending() != 0)
        fail("ignore pending");
    if (user_sig_last() != SIGTERM)
        fail("ignore last");
    user_puts("sigtest: ignore\n");
    if (user_sigaction(SIGTERM, SIG_DFL) != 0)
        fail("ignore reset");

    if (user_sigaction(SIGINT, on_block) != 0)
        fail("block action");
    if (user_sigprocmask(SIG_BLOCK, mask, &old) != 0 || old != 0)
        fail("block mask");
    if (user_kill(user_getpid(), SIGINT) != 0)
        fail("block kill");
    if (user_sig_pending() != (long)mask)
        fail("block pending");
    user_puts("sigtest: blocked\n");
    {
        u32 set = 1u;

        if (user_sigpending(0) != -1)
            fail("pending null");
        if (user_sigpending(&set) != 0)
            fail("pending query");
        if (set != mask)
            fail("pending set");
        user_puts("sigtest: pending PASS\n");
    }
    if (user_sigprocmask(SIG_UNBLOCK, mask, &old) != 0 || old != mask)
        fail("unblock mask");
    if (user_sig_pending() != 0)
        fail("unblock pending");
    user_puts("sigtest: mask PASS\n");
    if (user_sigaction(SIGINT, SIG_DFL) != 0)
        fail("block reset");

    if (user_sigaction(SIGINT, on_sigint) != 0)
        fail("sigaction");

    __asm__ volatile("mv s0, %0" : : "r"((unsigned long)&calls));
    if (user_kill(user_getpid(), SIGINT) != 0)
        fail("kill");
    if (calls != 2)
        fail("handler calls");
    if (user_sig_pending() != 0)
        fail("pending");
    if (user_sig_last() != SIGINT)
        fail("last");

    if (user_sigaction(SIGINT, 0) != 0)
        fail("reset");
    user_puts("sigtest: PASS calls 2 pending 0\n");

    calls = 0;
    if (user_sigaction(SIGCHLD, on_sigint) != 0)
        fail("sigchld action");
    {
        long pid = user_fork();
        long code;

        if (pid < 0)
            fail("fork");
        if (pid == 0) {
            user_exit(0);
            for (;;)
                ;
        }
        user_sleep(20);
        if (user_wait(pid, &code) != pid)
            fail("wait");
    }
    if (calls != 1)
        fail("chld calls");
    if (user_sig_pending() != 0)
        fail("chld pending");
    if (user_sig_last() != SIGCHLD)
        fail("chld last");
    user_puts("sigtest: SIGCHLD PASS calls 1\n");
    user_exit(0);
    for (;;)
        ;
}
