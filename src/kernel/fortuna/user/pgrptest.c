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

static void check_state(long pid, int stopped, const char *msg)
{
    long idx = find_slot(pid);
    long state;

    if (idx < 0)
        fail("pgrptest: pid vanished FAIL\n");
    state = user_proc_state(idx);
    if ((state == PSTATE_STOPPED) != stopped)
        fail(msg);
}

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

void user_entry(void)
{
    long fds[2];
    long pid_a;
    long pid_b;
    long pid_c;
    long code = 0;
    char got[3];
    long i;

    user_puts("pgrptest: start\n");
    if (user_pipe(fds) != 0)
        fail("pgrptest: pipe FAIL\n");

    pid_a = user_fork();
    if (pid_a < 0)
        fail("pgrptest: fork A FAIL\n");
    if (pid_a == 0) {
        char ready = 'A';

        (void)user_close(fds[0]);
        if (user_setpgid(0, 0) != 0)
            fail("pgrptest: child A setpgid FAIL\n");
        if (user_getpgid(0) != user_getpid())
            fail("pgrptest: child A getpgid FAIL\n");
        if (user_fd_write(fds[1], &ready, 1) != 1)
            fail("pgrptest: child A sync FAIL\n");
        for (i = 0; i < 40; i++)
            (void)user_sleep(1);
        user_exit(0);
        for (;;)
            ;
    }

    if (user_fd_read(fds[0], &got[0], 1) != 1 || got[0] != 'A')
        fail("pgrptest: parent A sync FAIL\n");

    pid_c = user_fork();
    if (pid_c < 0)
        fail("pgrptest: fork C FAIL\n");
    if (pid_c == 0) {
        char ready = 'C';

        (void)user_close(fds[0]);
        if (user_setsid() != user_getpid())
            fail("pgrptest: child C setsid FAIL\n");
        if (user_getpgid(0) != user_getpid() ||
            user_getsid(0) != user_getpid())
            fail("pgrptest: child C ids FAIL\n");
        if (user_fd_write(fds[1], &ready, 1) != 1)
            fail("pgrptest: child C sync FAIL\n");
        for (i = 0; i < 100; i++)
            (void)user_sleep(1);
        user_exit(0);
        for (;;)
            ;
    }

    if (user_fd_read(fds[0], &got[1], 1) != 1 || got[1] != 'C')
        fail("pgrptest: parent C sync FAIL\n");

    pid_b = user_fork();
    if (pid_b < 0)
        fail("pgrptest: fork B FAIL\n");
    if (pid_b == 0) {
        char ready = 'B';

        (void)user_close(fds[0]);
        if (user_setpgid(0, pid_a) != 0)
            fail("pgrptest: child B setpgid FAIL\n");
        if (user_getpgid(0) != pid_a)
            fail("pgrptest: child B getpgid FAIL\n");
        if (user_fd_write(fds[1], &ready, 1) != 1)
            fail("pgrptest: child B sync FAIL\n");
        for (i = 0; i < 40; i++)
            (void)user_sleep(1);
        user_exit(0);
        for (;;)
            ;
    }

    if (user_fd_read(fds[0], &got[2], 1) != 1 || got[2] != 'B')
        fail("pgrptest: parent B sync FAIL\n");
    (void)user_close(fds[0]);
    (void)user_close(fds[1]);

    (void)user_sleep(2);
    if (user_getpgid(pid_a) != pid_a)
        fail("pgrptest: A pgid FAIL\n");
    if (user_getpgid(pid_b) != pid_a)
        fail("pgrptest: B pgid FAIL\n");
    if (user_getsid(pid_a) != 1)
        fail("pgrptest: A sid FAIL\n");
    if (user_getsid(pid_b) != 1)
        fail("pgrptest: B sid FAIL\n");
    if (user_getsid(pid_c) != pid_c)
        fail("pgrptest: C sid FAIL\n");
    if (user_getpgid(pid_c) != pid_c)
        fail("pgrptest: C pgid FAIL\n");
    if (user_setpgid(pid_c, 1) != -1)
        fail("pgrptest: session leader setpgid FAIL\n");
    user_puts("pgrptest: group IDs PASS\n");

    if (user_kill(-pid_a, SIGSTOP) != 0)
        fail("pgrptest: group stop FAIL\n");
    (void)user_sleep(3);
    check_state(pid_a, 1, "pgrptest: A not stopped FAIL\n");
    check_state(pid_b, 1, "pgrptest: B not stopped FAIL\n");
    check_state(pid_c, 0, "pgrptest: C stopped by other session FAIL\n");
    user_puts("pgrptest: group stop PASS\n");

    if (user_kill(-pid_a, SIGCONT) != 0)
        fail("pgrptest: group cont FAIL\n");
    (void)user_sleep(2);
    check_state(pid_a, 0, "pgrptest: A still stopped FAIL\n");
    check_state(pid_b, 0, "pgrptest: B still stopped FAIL\n");
    user_puts("pgrptest: group cont PASS\n");

    if (user_kill(-pid_c, SIGKILL) != -1)
        fail("pgrptest: cross-session kill FAIL\n");
    user_puts("pgrptest: session isolation PASS\n");

    if (user_kill(-pid_a, SIGKILL) != 0)
        fail("pgrptest: group kill FAIL\n");
    if (user_wait(pid_a, &code) != pid_a || (u32)code != 0x80000009u)
        fail("pgrptest: wait A FAIL\n");
    if (user_wait(pid_b, &code) != pid_b || (u32)code != 0x80000009u)
        fail("pgrptest: wait B FAIL\n");
    user_puts("pgrptest: group kill PASS\n");

    if (user_kill(pid_c, SIGKILL) != 0)
        fail("pgrptest: kill C FAIL\n");
    if (user_wait(pid_c, &code) != pid_c || (u32)code != 0x80000009u)
        fail("pgrptest: wait C FAIL\n");

    user_puts("pgrptest: PASS\n");
    user_exit(0);
    for (;;)
        ;
}
