#include "lib.h"

#define PSTATE_STOPPED 6

static void fail(const char *msg) __attribute__((noreturn));

static void fail(const char *msg)
{
    user_puts(msg);
    user_exit(1);
    for (;;)
        ;
}

static long find_slot(long pid)
{
    long count = syscall3(SYS_THREAD_COUNT, 0, 0, 0);
    long i;

    for (i = 0; i < count; i++) {
        if (user_thread_pid(i) == pid)
            return i;
    }
    return -1;
}

static void on_sigcont(long sig, struct user_sigframe *frame)
{
    if (sig != SIGCONT)
        fail("stopconttest: wrong signal FAIL\n");
    user_puts("stopconttest: child SIGCONT handler\n");
    user_sigreturn(frame);
}

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    long fds[2];
    long pid;
    long idx;
    long state;
    long code = 0;
    char ready = 'R';
    char got = 0;
    long ret;

    user_puts("stopconttest: start\n");

    if (user_pipe(fds) != 0)
        fail("stopconttest: pipe FAIL\n");

    pid = user_fork();
    if (pid < 0)
        fail("stopconttest: fork FAIL\n");

    if (pid == 0) {
        (void)user_close(fds[0]);
        if (user_sigaction(SIGCONT, on_sigcont) != 0)
            fail("stopconttest: child sigaction FAIL\n");
        if (user_fd_write(fds[1], &ready, 1) != 1)
            fail("stopconttest: child sync FAIL\n");
        user_puts("stopconttest: child running\n");
        for (;;)
            (void)user_sleep(10);
    }

    (void)user_close(fds[1]);
    if (user_fd_read(fds[0], &got, 1) != 1 || got != 'R')
        fail("stopconttest: parent sync FAIL\n");
    (void)user_close(fds[0]);

    if (user_kill(pid, SIGSTOP) != 0)
        fail("stopconttest: stop FAIL\n");
    (void)user_sleep(3);

    idx = find_slot(pid);
    if (idx < 0)
        fail("stopconttest: child vanished FAIL\n");
    state = user_proc_state(idx);
    if (state != PSTATE_STOPPED)
        fail("stopconttest: stop state FAIL\n");
    user_puts("stopconttest: stopped PASS\n");

    ret = user_wait_options(pid, &code, WAIT_WUNTRACED);
    if (ret != pid || (u32)code != WAIT_STOP_CODE(SIGSTOP))
        fail("stopconttest: wait stopped FAIL\n");
    user_puts("stopconttest: wait stopped PASS\n");

    if (user_kill(pid, SIGCONT) != 0)
        fail("stopconttest: cont FAIL\n");
    ret = user_wait_options(pid, &code, WAIT_WCONTINUED);
    if (ret != pid || !WAIT_IS_CONTINUED(code))
        fail("stopconttest: wait cont FAIL\n");
    user_puts("stopconttest: wait cont PASS\n");
    (void)user_sleep(2);

    idx = find_slot(pid);
    if (idx < 0)
        fail("stopconttest: child vanished after cont FAIL\n");
    state = user_proc_state(idx);
    if (state == PSTATE_STOPPED)
        fail("stopconttest: cont state FAIL\n");
    user_puts("stopconttest: cont PASS\n");

    if (user_kill(pid, SIGSTOP) != 0)
        fail("stopconttest: re-stop FAIL\n");
    (void)user_sleep(2);
    idx = find_slot(pid);
    if (idx < 0 || user_proc_state(idx) != PSTATE_STOPPED)
        fail("stopconttest: re-stop state FAIL\n");
    if (user_kill(pid, SIGKILL) != 0)
        fail("stopconttest: kill stopped FAIL\n");
    ret = user_wait(pid, &code);
    if (ret != pid || (u32)code != 0x80000009u)
        fail("stopconttest: kill wait FAIL\n");
    user_puts("stopconttest: kill stopped PASS\n");
    user_puts("stopconttest: PASS\n");
    user_exit(0);
    for (;;)
        ;
}
