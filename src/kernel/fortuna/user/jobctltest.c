#include "lib.h"

#define PSTATE_STOPPED 6

void user_entry(void) __attribute__((section(".user_entry"), noreturn));

static int stage_fail(const char *stage)
{
    user_puts("jobctltest: ");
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

    for (i = 0; i < 400; i++) {
        if (state_of(pid) == want)
            return 0;
        (void)user_sleep(1);
    }
    return -1;
}

static int read_expect(long fd, char want)
{
    char c = 0;

    if (user_fd_read(fd, &c, 1) != 1)
        return -1;
    return c == want ? 0 : -1;
}

static void child_background_ttou(long ready, long go, long target_pgid,
                                  int blocked)
{
    char c = 'R';
    long ret;
    long target;

    /*
     * F003.27：后台组里调用 tcsetpgrp。SIGTTOU 默认时内核先投信号并把
     * 子进程停住；SIGTTOU 被屏蔽时直接改前台组，不投递也不停止。
     */
    (void)user_sigaction(SIGTTOU, (user_sighandler)SIG_DFL);
    if (blocked &&
        user_sigprocmask(SIG_BLOCK, 1u << (SIGTTOU - 1u), 0) != 0)
        user_exit(9);
    (void)user_setpgid(0, 0);
    if (user_fd_write(ready, &c, 1) != 1)
        user_exit(9);
    if (user_fd_read(go, &c, 1) != 1)
        user_exit(8);
    target = blocked ? user_getpid() : target_pgid;
    ret = user_tcsetpgrp(0, target);
    if (blocked) {
        c = ret == 0 ? 'Y' : 'N';
        (void)user_fd_write(ready, &c, 1);
        user_exit(c == 'Y' ? 0 : 1);
    }
    user_exit(1);
}

static int background_ttou_case(long self_pgid, int blocked)
{
    long ready[2];
    long go[2];
    long pid;
    long code = 0;

    if (user_pipe(ready) != 0 || user_pipe(go) != 0)
        return stage_fail("bg SIGTTOU pipe");
    pid = user_fork();
    if (pid == 0) {
        user_close(ready[0]);
        user_close(go[1]);
        child_background_ttou(ready[1], go[0], self_pgid, blocked);
    }
    if (pid < 0)
        return stage_fail("bg SIGTTOU fork");
    user_close(ready[1]);
    user_close(go[0]);
    if (user_setpgid(pid, pid) != 0 ||
        read_expect(ready[0], 'R') != 0)
        return stage_fail("bg ready");
    (void)user_fd_write(go[1], "G", 1);
    if (!blocked) {
        if (wait_state(pid, PSTATE_STOPPED) != 0 ||
            user_tcgetpgrp(0) != self_pgid)
            return stage_fail("bg state");
        (void)user_kill(pid, SIGKILL);
        if (user_wait(pid, &code) != pid || (u32)code != 0x80000009u)
            return stage_fail("bg kill");
    } else {
        if (read_expect(ready[0], 'Y') != 0)
            return stage_fail("bg blocked result");
        if (user_tcgetpgrp(0) != pid)
            return stage_fail("bg blocked fg");
        if (user_tcsetpgrp(0, self_pgid) != 0)
            return stage_fail("bg blocked restore");
        if (user_wait(pid, &code) != pid || code != 0)
            return stage_fail("bg blocked wait");
    }
    user_close(ready[0]);
    user_close(go[1]);
    user_puts(blocked ? "jobctltest: bg blocked PASS\n"
                      : "jobctltest: bg SIGTTOU PASS\n");
    return 0;
}

static void child_foreground(long ready, long go)
{
    char c = 'R';
    char result;
    long self;

    (void)user_setpgid(0, 0);
    if (user_fd_write(ready, &c, 1) != 1)
        user_exit(9);
    if (user_fd_read(go, &c, 1) != 1)
        user_exit(8);
    self = user_getpgid(0);
    result = self > 0 && user_tcgetpgrp(0) == self ? 'Y' : 'N';
    (void)user_fd_write(ready, &result, 1);
    user_exit(result == 'Y' ? 0 : 1);
}

static int child_foreground_case(long self_pgid)
{
    long ready[2];
    long go[2];
    long pid;
    char c = 0;

    if (user_pipe(ready) != 0 || user_pipe(go) != 0)
        return stage_fail("child foreground");
    pid = user_fork();
    if (pid == 0) {
        user_close(ready[0]);
        user_close(go[1]);
        child_foreground(ready[1], go[0]);
    }
    if (pid < 0)
        return stage_fail("child foreground");
    user_close(ready[1]);
    user_close(go[0]);
    if (user_setpgid(pid, pid) != 0 ||
        read_expect(ready[0], 'R') != 0 ||
        user_tcsetpgrp(0, pid) != 0 ||
        user_tcgetpgrp(0) != pid) {
        (void)user_fd_write(go[1], "G", 1);
        (void)user_fd_read(ready[0], &c, 1);
        (void)user_tcsetpgrp(0, self_pgid);
        (void)user_wait(pid, 0);
        return stage_fail("child foreground");
    }
    (void)user_fd_write(go[1], "G", 1);
    if (read_expect(ready[0], 'Y') != 0 ||
        user_tcsetpgrp(0, self_pgid) != 0 ||
        user_tcgetpgrp(0) != self_pgid) {
        (void)user_wait(pid, 0);
        return stage_fail("child foreground");
    }
    (void)user_wait(pid, 0);
    user_close(ready[0]);
    user_close(go[1]);
    user_puts("jobctltest: child foreground PASS\n");
    return 0;
}

static void child_session(long ready, long go)
{
    char c = 'R';
    char result;
    long sid;

    if (user_setsid() <= 0)
        user_exit(9);
    sid = user_getsid(0);
    if (user_fd_write(ready, &c, 1) != 1)
        user_exit(9);
    if (user_fd_read(go, &c, 1) != 1)
        user_exit(8);
    result = user_tcgetpgrp(0) == -1 &&
             user_tcsetpgrp(0, sid) == -1 ? 'Y' : 'N';
    (void)user_fd_write(ready, &result, 1);
    user_exit(result == 'Y' ? 0 : 1);
}

static int child_session_case(long self_pgid)
{
    long ready[2];
    long go[2];
    long pid;
    char c = 0;

    if (user_pipe(ready) != 0 || user_pipe(go) != 0)
        return stage_fail("session");
    pid = user_fork();
    if (pid == 0) {
        user_close(ready[0]);
        user_close(go[1]);
        child_session(ready[1], go[0]);
    }
    if (pid < 0)
        return stage_fail("session");
    user_close(ready[1]);
    user_close(go[0]);
    if (read_expect(ready[0], 'R') != 0 ||
        user_getsid(pid) != pid ||
        user_tcsetpgrp(0, pid) != -1) {
        (void)user_fd_write(go[1], "G", 1);
        (void)user_fd_read(ready[0], &c, 1);
        (void)user_wait(pid, 0);
        return stage_fail("session");
    }
    (void)user_fd_write(go[1], "G", 1);
    if (read_expect(ready[0], 'Y') != 0 ||
        user_tcgetpgrp(0) != self_pgid) {
        (void)user_wait(pid, 0);
        return stage_fail("session");
    }
    (void)user_wait(pid, 0);
    user_close(ready[0]);
    user_close(go[1]);
    user_puts("jobctltest: session PASS\n");
    return 0;
}

static int run(void)
{
    long self_pgid;
    long saved;
    long probe[2];

    user_puts("jobctltest: start\n");
    if (user_sigaction(SIGTTOU, (user_sighandler)SIG_IGN) != 0)
        return stage_fail("sigaction");
    self_pgid = user_getpgid(0);
    if (self_pgid <= 0 ||
        user_tcgetpgrp(0) != self_pgid ||
        user_tcgetpgrp(2) != self_pgid ||
        user_tcgetpgrp(9) != -1 ||
        user_tcsetpgrp(0, 0) != -1 ||
        user_tcsetpgrp(0, 9999) != -1) {
        return stage_fail("query");
    }
    saved = user_dup(0);
    if (saved < 0)
        return stage_fail("query");
    user_close(0);
    if (user_tcgetpgrp(0) != -1 ||
        user_tcsetpgrp(0, self_pgid) != -1) {
        (void)user_dup2(saved, 0);
        user_close(saved);
        return stage_fail("query");
    }
    if (user_dup2(saved, 0) != 0)
        return stage_fail("query");
    user_close(saved);
    if (user_tcgetpgrp(0) != self_pgid)
        return stage_fail("query");
    if (user_pipe(probe) != 0)
        return stage_fail("query");
    if (user_tcgetpgrp(probe[0]) != -1 ||
        user_tcsetpgrp(probe[0], self_pgid) != -1) {
        user_close(probe[0]);
        user_close(probe[1]);
        return stage_fail("query");
    }
    user_close(probe[0]);
    user_close(probe[1]);
    if (user_tcsetpgrp(0, self_pgid) != 0 ||
        user_tcgetpgrp(0) != self_pgid)
        return stage_fail("query");
    user_puts("jobctltest: query PASS\n");

    if (child_foreground_case(self_pgid) != 0)
        return 1;
    if (background_ttou_case(self_pgid, 0) != 0)
        return 1;
    if (background_ttou_case(self_pgid, 1) != 0)
        return 1;
    if (child_session_case(self_pgid) != 0)
        return 1;

    user_puts("jobctltest: finish PASS\n");
    return 0;
}

void user_entry(void)
{
    user_exit(run());
    for (;;)
        ;
}
