#include "lib.h"

#define PSTATE_STOPPED 6

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

static int stage_fail(const char *stage)
{
    user_puts("ttictest: ");
    user_puts(stage);
    user_puts(" FAIL\n");
    return 1;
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

static long state_of(long pid)
{
    long slot = find_slot(pid);

    return slot >= 0 ? user_proc_state(slot) : -1;
}

static int wait_state(long pid, long want)
{
    long i;

    for (i = 0; i < 40; i++) {
        if (state_of(pid) == want)
            return 0;
        (void)user_sleep(1);
    }
    return -1;
}

static void child_ttin(void)
{
    char c = 0;

    (void)user_sigaction(SIGTTIN, (user_sighandler)SIG_DFL);
    (void)user_setpgid(0, 0);
    if (user_fd_read(0, &c, 1) == -3)
        user_exit(5);
    user_exit(6);
}

static int ttin_case(void)
{
    long pid;
    long code = 0;

    pid = user_fork();
    if (pid == 0)
        child_ttin();
    if (pid < 0)
        return stage_fail("TTin fork");
    if (user_setpgid(pid, pid) != 0)
        return stage_fail("TTin setpgid");
    if (wait_state(pid, PSTATE_STOPPED) != 0)
        return stage_fail("TTin stop");
    if (user_kill(pid, SIGKILL) != 0)
        return stage_fail("TTin kill");
    if (user_wait(pid, &code) != pid || (u32)code != 0x80000009u)
        return stage_fail("TTin wait");
    user_puts("ttictest: TTIN PASS\n");
    return 0;
}

static void child_ttou(long result_fd)
{
    char c = '\0';

    (void)user_sigaction(SIGTTOU, (user_sighandler)SIG_DFL);
    (void)user_setpgid(0, 0);
    for (;;) {
        long ret = user_fd_write(1, &c, 1);

        if (ret == 1)
            break;
        if (ret != -3)
            user_exit(2);
    }
    c = 'W';
    if (user_fd_write(result_fd, &c, 1) != 1)
        user_exit(3);
    user_exit(0);
}

static int ttou_case(long self_pgid)
{
    long result[2];
    long pid;
    char c = 0;
    long code = 0;

    if (user_pipe(result) != 0)
        return stage_fail("TTou pipe");
    pid = user_fork();
    if (pid == 0) {
        user_close(result[0]);
        child_ttou(result[1]);
    }
    if (pid < 0)
        return stage_fail("TTou fork");
    user_close(result[1]);
    if (user_setpgid(pid, pid) != 0)
        return stage_fail("TTou setpgid");
    if (wait_state(pid, PSTATE_STOPPED) != 0)
        return stage_fail("TTou stop");
    if (user_tcsetpgrp(0, pid) != 0)
        return stage_fail("TTou fg");
    if (user_kill(pid, SIGCONT) != 0)
        return stage_fail("TTou cont");
    if (user_fd_read(result[0], &c, 1) != 1 || c != 'W') {
        (void)user_tcsetpgrp(0, self_pgid);
        (void)user_wait(pid, 0);
        return stage_fail("TTou result");
    }
    if (user_tcsetpgrp(0, self_pgid) != 0)
        return stage_fail("TTou restore");
    if (user_wait(pid, &code) != pid || code != 0)
        return stage_fail("TTou wait");
    user_close(result[0]);
    user_puts("ttictest: TTOU PASS\n");
    return 0;
}

static void child_tstp(long ready_fd)
{
    char c = 'R';

    if (user_fd_write(ready_fd, &c, 1) != 1)
        user_exit(4);
    for (;;)
        (void)user_sleep(1);
}

static int tstp_case(void)
{
    long ready[2];
    long pid;
    long code = 0;
    char c = 0;

    if (user_pipe(ready) != 0)
        return stage_fail("TSTP pipe");
    pid = user_fork();
    if (pid == 0) {
        user_close(ready[0]);
        child_tstp(ready[1]);
    }
    if (pid < 0)
        return stage_fail("TSTP fork");
    user_close(ready[1]);
    if (user_fd_read(ready[0], &c, 1) != 1 || c != 'R' ||
        user_kill(pid, SIGTSTP) != 0)
        return stage_fail("TSTP stop");
    if (wait_state(pid, PSTATE_STOPPED) != 0)
        return stage_fail("TSTP state");
    if (user_kill(pid, SIGCONT) != 0 ||
        user_kill(pid, SIGTERM) != 0)
        return stage_fail("TSTP cont");
    if (user_wait(pid, &code) != pid || (u32)code != 0x8000000fu)
        return stage_fail("TSTP wait");
    user_close(ready[0]);
    user_puts("ttictest: TSTP PASS\n");
    return 0;
}

static int winsize_case(void)
{
    struct winsize win;
    u32 old_mask = 0;
    u32 bit = 1u << (SIGWINCH - 1u);

    if (user_ioctl(0, TIOCGWINSZ, &win) != 0)
        return stage_fail("winsize get");
    if (user_sigprocmask(SIG_BLOCK, bit, &old_mask) != 0)
        return stage_fail("winsize block");
    win.ws_col = (unsigned short)(win.ws_col == 81u ? 80u : 81u);
    if (user_ioctl(0, TIOCSWINSZ, &win) != 0)
        return stage_fail("winsize set");
    if (((u32)user_sig_pending() & bit) == 0u)
        return stage_fail("winsize signal");
    win.ws_col = 80u;
    (void)user_ioctl(0, TIOCSWINSZ, &win);
    (void)user_sigprocmask(SIG_SETMASK, old_mask, 0);
    user_puts("ttictest: WINCH PASS\n");
    return 0;
}

static int run(void)
{
    long self_pgid;
    struct termios term;
    tcflag_t saved_lflag;

    user_puts("ttictest: start\n");
    if (user_sigaction(SIGTTOU, (user_sighandler)SIG_IGN) != 0)
        return stage_fail("sigaction");
    self_pgid = user_getpgid(0);
    if (self_pgid <= 0 || user_tcgetpgrp(0) != self_pgid)
        return stage_fail("query");
    (void)user_tcsetpgrp(0, self_pgid);
    if (ttin_case() != 0)
        return 1;
    /*
     * Linux 默认 TOSTOP=0，后台写终端不产生 SIGTTOU；TTou 用例先通过
     * termios 打开 TOSTOP，顺便验证 SYS_IOCTL 的 TCGETS/TCSETS。
     */
    if (user_ioctl(0, TCGETS, &term) != 0)
        return stage_fail("TCGETS");
    saved_lflag = term.c_lflag;
    term.c_lflag |= TOSTOP;
    if (user_ioctl(0, TCSETS, &term) != 0)
        return stage_fail("TCSETS");
    if (ttou_case(self_pgid) != 0)
        return 1;
    term.c_lflag = saved_lflag;
    if (user_ioctl(0, TCSETS, &term) != 0)
        return stage_fail("restore TOSTOP");
    if (tstp_case() != 0)
        return 1;
    if (winsize_case() != 0)
        return 1;
    user_puts("ttictest: PASS\n");
    return 0;
}

void user_entry(void)
{
    user_exit(run());
    for (;;)
        ;
}
