#include "user/lib.h"

static void fail(const char *why)
{
    user_puts("restarttest: FAIL ");
    user_puts(why);
    user_puts("\n");
    user_exit(1);
    for (;;)
        ;
}

static void on_sigchld(long sig, struct user_sigframe *frame)
{
    if (sig != SIGCHLD)
        fail("handler sig");
    user_puts("restarttest: handler\n");
    (void)user_sigreturn(frame);
    for (;;)
        ;
}

static void run_case(u32 flags, const char *name)
{
    long fds[2];
    long pid;
    long code;
    long ret;
    char buf[2];

    if (user_sigaction_flags(SIGCHLD, on_sigchld, flags) != 0)
        fail("sigaction flags");
    if (user_pipe(fds) != 0)
        fail("pipe");

    pid = user_fork();
    if (pid < 0)
        fail("fork");
    if (pid == 0) {
        (void)user_close(fds[0]);
        user_sleep(5);
        (void)user_close(fds[1]);
        user_exit(0);
        for (;;)
            ;
    }

    (void)user_close(fds[1]);
    ret = user_fd_read(fds[0], buf, 2);
    if ((flags & SA_RESTART) != 0) {
        if (ret != 0)
            fail("restart read");
    } else {
        if (ret != -3)
            fail("eintr read");
        ret = user_fd_read(fds[0], buf, 2);
        if (ret != 0)
            fail("eof read");
    }
    (void)user_close(fds[0]);

    if (user_wait(pid, &code) != pid || code != 0)
        fail("wait");
    user_puts("restarttest: ");
    user_puts(name);
    user_puts(" PASS\n");
}

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    user_puts("restarttest: start\n");
    run_case(0, "EINTR");
    run_case(SA_RESTART, "SA_RESTART");
    user_puts("restarttest: PASS\n");
    user_exit(0);
    for (;;)
        ;
}
