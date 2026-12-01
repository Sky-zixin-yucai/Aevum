#include "user/lib.h"

static void fail(const char *why)
{
    user_puts("sigwaittest: FAIL ");
    user_puts(why);
    user_puts("\n");
    user_exit(1);
    for (;;)
        ;
}

static void on_sigint(long sig, struct user_sigframe *frame)
{
    (void)sig;
    (void)frame;
    fail("handler called");
}

static void child(void) __attribute__((noreturn));

static void child(void)
{
    u32 mask = 1u << (SIGINT - 1u);
    u32 old = 0;
    u32 after = 0;
    u32 sig = 0;

    if (user_sigwait(0, &sig) != -1)
        fail("empty set");
    if (user_sigwait(mask, 0) != -1)
        fail("null out");
    if (user_sigwait(mask, &sig) != -1)
        fail("unblocked set");

    if (user_sigaction(SIGINT, on_sigint) != 0)
        fail("sigaction");
    if (user_sigprocmask(SIG_BLOCK, mask, &old) != 0 || old != 0)
        fail("block mask");
    if (user_sigwait(mask, (u32 *)1) != -1)
        fail("bad out");

    if (user_sigwait(mask, &sig) != 0)
        fail("wait");
    if (sig != SIGINT)
        fail("wait sig");
    if (user_sig_pending() != 0)
        fail("wait pending");
    if (user_sig_last() != SIGINT)
        fail("wait last");
    user_puts("sigwaittest: wait PASS\n");

    if (user_kill(user_getpid(), SIGINT) != 0)
        fail("take kill");
    if (user_sig_pending() != (long)mask)
        fail("take pending");
    if (user_sigwait(mask, &sig) != 0 || sig != SIGINT)
        fail("take");
    if (user_sig_pending() != 0)
        fail("take pending 0");
    if (user_sig_last() != SIGINT)
        fail("take last");
    user_puts("sigwaittest: take PASS\n");

    if (user_sigprocmask(SIG_BLOCK, 0, &after) != 0)
        fail("read mask");
    if (after != mask)
        fail("mask changed");
    user_puts("sigwaittest: mask PASS\n");
    user_exit(0);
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
    if (pid == 0)
        child();

    user_sleep(20);
    if (user_kill(pid, SIGINT) != 0)
        fail("kill");
    if (user_wait(pid, &code) != pid)
        fail("wait child");
    if (code != 0)
        fail("child code");
    user_puts("sigwaittest: PASS\n");
    user_exit(0);
    for (;;)
        ;
}
