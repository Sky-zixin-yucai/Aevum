#include "user/lib.h"

static void fail(const char *why)
{
    user_puts("pipetest: FAIL ");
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
    u32 mask = 1u << (SIGPIPE - 1u);
    u32 old = 0;

    if (user_sigaction(SIGPIPE, (user_sighandler)SIG_IGN) != 0)
        fail("ignore action");
    if (user_sigprocmask(SIG_BLOCK, mask, &old) != 0 || old != 0)
        fail("ignore block");
    if (user_pipe(pfd) != 0)
        fail("ignore pipe");
    if (user_close(pfd[0]) != 0)
        fail("ignore close read");
    if (user_fd_write(pfd[1], "x", 1) != EPIPE)
        fail("ignore write");
    if (user_sig_pending() != 0)
        fail("ignore pending");
    if (user_sigprocmask(SIG_UNBLOCK, mask, 0) != 0)
        fail("ignore unblock");
    if (user_sig_pending() != 0)
        fail("ignore blocked pending");
    if (user_close(pfd[1]) != 0)
        fail("ignore close write");
    user_puts("pipetest: ignore EPIPE\n");

    if (user_pipe(pfd) != 0)
        fail("default pipe");
    {
        long pid = user_fork();
        long code;

        if (pid < 0)
            fail("default fork");
        if (pid == 0) {
            if (user_close(pfd[0]) != 0)
                user_exit(2);
            if (user_sigaction(SIGPIPE, (user_sighandler)SIG_DFL) != 0)
                user_exit(3);
            if (user_fd_write(pfd[1], "x", 1) != EPIPE)
                user_exit(4);
            user_exit(0);
            for (;;)
                ;
        }
        if (user_close(pfd[0]) != 0 || user_close(pfd[1]) != 0)
            fail("default close parent");
        if (user_wait(pid, &code) != pid)
            fail("default wait");
        if ((unsigned long)code != 0x8000000du)
            fail("default code");
    }
    user_puts("pipetest: default\n");
    user_exit(0);
    for (;;)
        ;
}
