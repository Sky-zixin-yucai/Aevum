#include "user/lib.h"

/*
 * F003.27：shell 作业表最多跟踪 4 个后台作业。用户代码页是只读的，
 * 所以表本身放在 user_main 的栈上，通过指针传给内建命令，不设可写全局。
 */
#define SHELL_JOB_MAX 4u
#define SHELL_JOB_FREE 0u
#define SHELL_JOB_RUNNING 1u
#define SHELL_JOB_STOPPED 2u

struct shell_job {
    u32 pid;
    u32 pgid;
    u8 state;
};

static void write_str(const char *s)
{
    u32 n = 0;

    while (s[n] != '\0')
        n++;
    user_fd_write(1, s, n);
}

static void write_char(char c)
{
    user_fd_write(1, &c, 1);
}

static void write_u32(u32 value)
{
    char buf[10];
    u32 n = 0;

    if (value == 0) {
        write_char('0');
        return;
    }
    while (value != 0) {
        buf[n++] = (char)('0' + value % 10u);
        value /= 10u;
    }
    while (n != 0)
        write_char(buf[--n]);
}

static int streq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static char *skip_spaces(char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    return s;
}

static u32 str_len(const char *s)
{
    u32 n = 0;

    while (s[n] != '\0')
        n++;
    return n;
}

static int parse_u32(char **s, u32 *out)
{
    char *p = *s;
    u32 value = 0;

    if (*p < '0' || *p > '9')
        return 0;
    while (*p >= '0' && *p <= '9') {
        u32 digit = (u32)(*p - '0');

        if (value > (0xffffffffu - digit) / 10u)
            return 0;
        value = value * 10u + digit;
        p++;
    }
    if (*p != '\0' && *p != ' ' && *p != '\t')
        return 0;
    *s = p;
    *out = value;
    return 1;
}

static void trim_tail(char *s)
{
    u32 n = 0;

    while (s[n] != '\0')
        n++;
    while (n != 0 && (s[n - 1u] == ' ' || s[n - 1u] == '\t'))
        n--;
    s[n] = '\0';
}

static void split_cmd(char *text, char **cmd, char **arg)
{
    char *p;

    *cmd = skip_spaces(text);
    trim_tail(*cmd);
    *arg = 0;
    for (p = *cmd; *p != '\0'; p++) {
        if (*p == ' ' || *p == '\t') {
            *p = '\0';
            *arg = skip_spaces(p + 1);
            trim_tail(*arg);
            break;
        }
    }
}

static void run_command(char *cmd, char *arg, struct shell_job *jobs);
static void run_pipeline(char *left, char *right, struct shell_job *jobs);
static void run_redirect(char *text, char *path, int mode,
                         struct shell_job *jobs);
static long job_alloc(struct shell_job *jobs, u32 pid, u32 pgid);
static void job_child_signals(void);

static void cmd_help(void)
{
    write_str("help    show this list\n");
    write_str("echo    print arguments\n");
    write_str("uptime  print scheduler ticks\n");
    write_str("ps      list slots, process state and block count\n");
    write_str("pid     print current process id\n");
    write_str("ls      list ramfs and disk files\n");
    write_str("cat     print a file\n");
    write_str("write   overwrite bytes: write <path> [@offset] <text>\n");
    write_str("cache   print block cache counters\n");
    write_str("touch   create an empty disk file: touch <path>\n");
    write_str("append  append text: append <path> <text>\n");
    write_str("truncate shrink a disk file: truncate <path> <size>\n");
    write_str("exec    replace this image with a raw user program\n");
    write_str("fork    fork and wait: child exits with code 7\n");
    write_str("spawn   fork a sleeping background job and print pid\n");
    write_str("jobs    list background jobs with id, pid and state\n");
    write_str("fg      bring a job to the terminal: fg <job>\n");
    write_str("bg      resume a stopped job in background: bg <job>\n");
    write_str("kill    send a signal: kill <pid> [sig] (default 15, 18 cont, 19 stop)\n");
    write_str("wait    reap a zombie child: wait <pid>\n");
    write_str("sig     print current pending mask and last signal\n");
    write_str("ppid    print parent pid: ppid [pid]\n");
    write_str("orphan  fork a child that leaves a sleeping grandchild\n");
    write_str("        orphan [child-sig] kills the child instead of exit\n");
    write_str("sink    copy fd0 to fd1\n");
    write_str("a | b   one pipe: left stdout -> right stdin (b=sink)\n");
    write_str("cmd > p, cmd < p, cmd >> p redirect\n");
    write_str("clear   clear the terminal\n");
    write_str("exit    leave the shell (also Ctrl-D)\n");
}

static void cmd_ls(void)
{
    long count = syscall3(SYS_VFS_COUNT, 0, 0, 0);
    long i;

    for (i = 0; i < count; i++) {
        char name[24];
        long size = syscall3(SYS_VFS_INFO, i, (long)name,
                             (long)sizeof(name));

        if (size < 0)
            continue;
        write_str("/");
        write_str(name);
        write_str("  ");
        write_u32((u32)size);
        write_str(" bytes\n");
    }
}

static void cmd_cat(const char *path)
{
    char buf[128];
    long fd;
    long n;
    char last = '\0';

    if (path == 0 || *path == '\0') {
        write_str("cat: missing path\n");
        return;
    }

    fd = user_open(path, FD_RDONLY);
    if (fd < 0) {
        write_str("cat: no such file: ");
        write_str(path);
        write_char('\n');
        return;
    }

    while ((n = user_fd_read(fd, buf, sizeof(buf))) > 0) {
        for (long i = 0; i < n; i++)
            write_char(buf[i]);
        last = buf[n - 1];
    }
    if (n < 0) {
        write_str("cat: read failed\n");
        user_close(fd);
        return;
    }
    user_close(fd);

    if (last != '\n')
        write_char('\n');
}

static void cmd_sink(void)
{
    char buf[64];
    long n;

    while ((n = user_fd_read(0, buf, sizeof(buf))) > 0)
        user_fd_write(1, buf, (u32)n);
}

static void cmd_write(char *arg)
{
    char *path;
    char *text;
    char *p;
    long fd;
    long n;
    u32 len;
    u32 offset = 0;

    if (arg == 0 || *arg == '\0') {
        write_str("write: usage: write <path> [@offset] <text>\n");
        return;
    }
    path = arg;
    for (p = path; *p != '\0' && *p != ' ' && *p != '\t'; p++)
        ;
    if (*p == '\0') {
        write_str("write: missing text\n");
        return;
    }
    *p = '\0';
    text = skip_spaces(p + 1);
    trim_tail(text);
    if (*text == '@') {
        text++;
        if (!parse_u32(&text, &offset)) {
            write_str("write: bad offset\n");
            return;
        }
        text = skip_spaces(text);
    }
    if (*text == '\0') {
        write_str("write: missing text\n");
        return;
    }

    fd = user_open(path, FD_WRONLY);
    if (fd < 0) {
        write_str("write: no such file or read-only: ");
        write_str(path);
        write_char('\n');
        return;
    }
    if (offset != 0 && user_fd_seek(fd, offset) < 0) {
        write_str("write: offset out of range\n");
        user_close(fd);
        return;
    }

    len = str_len(text);
    n = user_fd_write(fd, text, len);
    if (n < 0) {
        write_str("write: failed (read-only or out of range)\n");
        user_close(fd);
        return;
    }
    user_close(fd);
    write_str("write: ");
    write_u32((u32)n);
    write_str(" bytes\n");
}

static void cmd_cache(void)
{
    write_str("cache hits ");
    write_u32((u32)user_block_stat(0));
    write_str(" misses ");
    write_u32((u32)user_block_stat(1));
    write_str(" writes ");
    write_u32((u32)user_block_stat(2));
    write_str(" pipes ");
    write_u32((u32)user_pipe_count());
    write_char('\n');
}

static void cmd_touch(char *arg)
{
    long result;

    if (arg == 0 || *arg == '\0') {
        write_str("touch: usage: touch <path>\n");
        return;
    }
    trim_tail(arg);
    if (*arg == '\0') {
        write_str("touch: usage: touch <path>\n");
        return;
    }
    result = user_vfs_create(arg);
    if (result < 0) {
        write_str("touch: failed (existing, full, or read-only)\n");
        return;
    }
    write_str("touch: created ");
    write_str(arg);
    write_char('\n');
}

static void cmd_append(char *arg)
{
    char *path;
    char *text;
    char *p;
    long index;
    long n;

    if (arg == 0 || *arg == '\0') {
        write_str("append: usage: append <path> <text>\n");
        return;
    }
    path = arg;
    for (p = path; *p != '\0' && *p != ' ' && *p != '\t'; p++)
        ;
    if (*p == '\0') {
        write_str("append: missing text\n");
        return;
    }
    *p = '\0';
    text = skip_spaces(p + 1);
    trim_tail(text);
    if (*text == '\0') {
        write_str("append: missing text\n");
        return;
    }
    index = syscall3(SYS_VFS_OPEN, (long)path, 0, 0);
    if (index < 0) {
        write_str("append: no such file: ");
        write_str(path);
        write_char('\n');
        return;
    }
    n = user_vfs_append(index, text, str_len(text));
    if (n < 0) {
        write_str("append: failed (read-only or size limit)\n");
        return;
    }
    write_str("append: ");
    write_u32((u32)n);
    write_str(" bytes\n");
}

static void cmd_truncate(char *arg)
{
    char *path;
    char *text;
    char *p;
    long index;
    long n;
    u32 size;

    if (arg == 0 || *arg == '\0') {
        write_str("truncate: usage: truncate <path> <size>\n");
        return;
    }
    path = arg;
    for (p = path; *p != '\0' && *p != ' ' && *p != '\t'; p++)
        ;
    if (*p == '\0') {
        write_str("truncate: missing size\n");
        return;
    }
    *p = '\0';
    text = skip_spaces(p + 1);
    trim_tail(text);
    if (!parse_u32(&text, &size) || *skip_spaces(text) != '\0') {
        write_str("truncate: bad size\n");
        return;
    }
    index = syscall3(SYS_VFS_OPEN, (long)path, 0, 0);
    if (index < 0) {
        write_str("truncate: no such file: ");
        write_str(path);
        write_char('\n');
        return;
    }
    n = user_vfs_truncate(index, size);
    if (n < 0) {
        write_str("truncate: failed (larger than file or read-only)\n");
        return;
    }
    write_str("truncate: ");
    write_u32(size);
    write_str(" bytes\n");
}

static void cmd_exec(const char *path)
{
    if (path == 0 || *path == '\0') {
        write_str("exec: missing path\n");
        return;
    }
    if (user_exec(path) < 0) {
        write_str("exec: failed: ");
        write_str(path);
        write_char('\n');
    }
}

static void cmd_fork(void)
{
    volatile long guard = 0x1234;
    long pid = user_fork();
    long code = 0;
    long reaped;

    if (pid < 0) {
        write_str("fork: failed\n");
        return;
    }
    if (pid == 0) {
        job_child_signals();
        guard = 0x5678;
        write_str("child: pid ");
        write_u32((u32)user_getpid());
        write_char('\n');
        user_exit(guard == 0x5678 ? 7 : 8);
        for (;;)
            ;
    }

    write_str("parent: forked ");
    write_u32((u32)pid);
    write_char('\n');
    reaped = user_wait(pid, &code);
    if (reaped < 0) {
        write_str("wait: failed\n");
        return;
    }
    write_str("parent: wait pid ");
    write_u32((u32)reaped);
    write_str(" code ");
    write_u32((u32)code);
    write_str(guard == 0x1234 ? " stack isolated\n" : " stack shared\n");
}

static void cmd_spawn(struct shell_job *jobs)
{
    long slot;
    long pid;
    long job;
    long i;
    u32 code = 0;

    for (slot = 0; slot < (long)SHELL_JOB_MAX; slot++) {
        if (jobs[slot].state == SHELL_JOB_FREE)
            break;
    }
    if (slot == (long)SHELL_JOB_MAX) {
        write_str("spawn: job table full\n");
        return;
    }

    pid = user_fork();
    if (pid < 0) {
        write_str("spawn: failed\n");
        return;
    }
    if (pid == 0) {
        job_child_signals();
        (void)user_setpgid(0, 0);
        /*
         * 单次长睡眠会被 SIGCONT 提前唤醒并直接退出；按 10 tick 分段，
         * 停止再继续后仍能保持约 12 秒的运行窗口供 fg/bg 验收。
         */
        for (i = 0; i < 120; i++)
            user_sleep(10);
        user_exit(0);
        for (;;)
            ;
    }
    if (user_setpgid(pid, pid) != 0) {
        (void)user_kill(pid, SIGKILL);
        (void)user_wait(pid, (long *)&code);
        write_str("spawn: setpgid failed\n");
        return;
    }
    job = job_alloc(jobs, (u32)pid, (u32)pid);
    if (job < 0) {
        (void)user_kill(pid, SIGKILL);
        (void)user_wait(pid, (long *)&code);
        write_str("spawn: job table full\n");
        return;
    }
    write_str("spawn: pid ");
    write_u32((u32)pid);
    write_str(" job ");
    write_u32((u32)job);
    write_char('\n');
}

static void cmd_kill(char *arg)
{
    u32 pid;
    u32 sig = SIGTERM;
    char *p = arg ? skip_spaces(arg) : "";

    if (!parse_u32(&p, &pid)) {
        write_str("kill: usage: kill <pid> [sig]\n");
        return;
    }
    p = skip_spaces(p);
    if (*p != '\0' && !parse_u32(&p, &sig)) {
        write_str("kill: bad signal\n");
        return;
    }
    if (user_kill((long)pid, (long)sig) < 0) {
        write_str("kill: failed\n");
        return;
    }
    write_str("kill: pid ");
    write_u32(pid);
    write_str(" sig ");
    write_u32(sig);
    write_char('\n');
}

static void write_wait_code(u32 code)
{
    write_str(" code ");
    write_u32(code);
    if ((code & 0x80000000u) != 0) {
        write_str(" sig ");
        write_u32(code & 0x7fffffffu);
    }
}

static long find_thread_by_pid(u32 pid)
{
    long count = syscall3(SYS_THREAD_COUNT, 0, 0, 0);
    long i;

    for (i = 0; i < count; i++) {
        if ((u32)user_thread_pid(i) == pid)
            return i;
    }
    return -1;
}

static void job_child_signals(void)
{
    (void)user_sigaction(SIGTTOU, (user_sighandler)SIG_DFL);
    (void)user_sigaction(SIGTTIN, (user_sighandler)SIG_DFL);
    (void)user_sigaction(SIGTSTP, (user_sighandler)SIG_DFL);
}

static long job_alloc(struct shell_job *jobs, u32 pid, u32 pgid)
{
    long i;

    for (i = 0; i < (long)SHELL_JOB_MAX; i++) {
        if (jobs[i].state != SHELL_JOB_FREE)
            continue;
        jobs[i].pid = pid;
        jobs[i].pgid = pgid;
        jobs[i].state = SHELL_JOB_RUNNING;
        return i + 1;
    }
    return -1;
}

static void job_release(struct shell_job *jobs, long index)
{
    jobs[index].pid = 0;
    jobs[index].pgid = 0;
    jobs[index].state = SHELL_JOB_FREE;
}

/*
 * 0 空闲，1 运行，2 停止，-1 已回收/已消失。ZOMBIE 在这里 reap，
 * 避免 jobs 轮询留下僵尸。
 */
static int job_update(struct shell_job *jobs, long index)
{
    struct shell_job *job = &jobs[index];
    long slot;
    long state;
    u32 code = 0;

    if (job->state == SHELL_JOB_FREE)
        return 0;
    slot = find_thread_by_pid(job->pid);
    if (slot < 0) {
        job_release(jobs, index);
        return -1;
    }
    state = user_proc_state(slot);
    if (state == 5) {
        if (user_wait((long)job->pid, (long *)&code) != (long)job->pid)
            return 1;
        job_release(jobs, index);
        return -1;
    }
    if (state == 6) {
        job->state = SHELL_JOB_STOPPED;
        return 2;
    }
    job->state = SHELL_JOB_RUNNING;
    return 1;
}

static void cmd_jobs(struct shell_job *jobs)
{
    long i;
    long shown = 0;
    long state;

    for (i = 0; i < (long)SHELL_JOB_MAX; i++) {
        struct shell_job *job = &jobs[i];

        if (job->state == SHELL_JOB_FREE)
            continue;
        state = job_update(jobs, i);
        if (state <= 0)
            continue;
        shown = 1;
        write_u32((u32)i + 1u);
        write_char(' ');
        if (state == 1) {
            write_str("pid ");
            write_u32(job->pid);
            write_str(" running\n");
        } else {
            write_str("stopped\n");
        }
    }
    if (!shown)
        write_str("jobs: none\n");
}

static void cmd_fg(struct shell_job *jobs, char *arg)
{
    u32 id;
    u32 self_pgid;
    char *p = arg ? skip_spaces(arg) : "";
    struct shell_job *job;
    u32 code = 0;
    long state;
    int restored;

    if (!parse_u32(&p, &id) || id == 0 || id > SHELL_JOB_MAX ||
        jobs[id - 1u].state == SHELL_JOB_FREE) {
        write_str("fg: usage: fg <job>\n");
        return;
    }
    state = job_update(jobs, (long)id - 1);
    if (state <= 0) {
        write_str("fg: done\n");
        return;
    }
    job = &jobs[id - 1u];
    self_pgid = (u32)user_getpgid(0);
    if (self_pgid == 0)
        self_pgid = 1u;
    if (user_tcsetpgrp(0, (long)job->pgid) < 0) {
        write_str("fg: tty\n");
        return;
    }
    if (state == 2 && user_kill(-(long)job->pgid, SIGCONT) < 0) {
        (void)user_tcsetpgrp(0, (long)self_pgid);
        write_str("fg: cont\n");
        return;
    }

    if (user_wait_options((long)job->pid, (long *)&code,
                          WAIT_WUNTRACED) < 0) {
        (void)user_tcsetpgrp(0, (long)self_pgid);
        write_str("fg: wait\n");
        return;
    }
    restored = user_tcsetpgrp(0, (long)self_pgid) >= 0;
    if (WAIT_IS_STOPPED(code)) {
        job->state = SHELL_JOB_STOPPED;
        write_str("fg: stopped\n");
    } else {
        job_release(jobs, (long)id - 1);
        write_str("fg: done\n");
    }
    if (!restored)
        write_str("fg: tty restore\n");
}

static void cmd_bg(struct shell_job *jobs, char *arg)
{
    u32 id;
    char *p = arg ? skip_spaces(arg) : "";
    struct shell_job *job;
    long state;

    if (!parse_u32(&p, &id) || id == 0 || id > SHELL_JOB_MAX ||
        jobs[id - 1u].state == SHELL_JOB_FREE) {
        write_str("bg: usage: bg <job>\n");
        return;
    }
    state = job_update(jobs, (long)id - 1);
    if (state <= 0) {
        write_str("bg: done\n");
        return;
    }
    job = &jobs[id - 1u];
    if (state == 1) {
        write_str("bg: running\n");
        return;
    }
    if (user_kill(-(long)job->pgid, SIGCONT) < 0) {
        write_str("bg: cont\n");
        return;
    }
    job->state = SHELL_JOB_RUNNING;
    write_str("bg: resumed\n");
}

static long find_thread_by_ppid(u32 ppid, u32 exclude)
{
    long count = syscall3(SYS_THREAD_COUNT, 0, 0, 0);
    long i;

    for (i = 0; i < count; i++) {
        u32 pid = (u32)user_thread_pid(i);

        if (pid == 0 || pid == exclude)
            continue;
        if ((u32)user_proc_ppid(i) == ppid)
            return i;
    }
    return -1;
}

static void cmd_wait(char *arg)
{
    u32 pid;
    u32 code = 0;
    long reaped;
    char *p = arg ? skip_spaces(arg) : "";

    if (!parse_u32(&p, &pid)) {
        write_str("wait: usage: wait <pid>\n");
        return;
    }
    reaped = user_wait((long)pid, (long *)&code);
    if (reaped < 0) {
        write_str("wait: failed\n");
        return;
    }
    write_str("wait: pid ");
    write_u32((u32)reaped);
    write_wait_code(code);
    write_char('\n');
}

static void cmd_ppid(char *arg)
{
    u32 pid;
    long slot;
    char *p = arg ? skip_spaces(arg) : "";

    if (*p == '\0') {
        pid = (u32)user_getpid();
    } else if (!parse_u32(&p, &pid)) {
        write_str("ppid: usage: ppid [pid]\n");
        return;
    }
    slot = find_thread_by_pid(pid);
    if (slot < 0) {
        write_str("ppid: no such pid\n");
        return;
    }
    write_str("ppid: pid ");
    write_u32(pid);
    write_str(" ppid ");
    write_u32((u32)user_proc_ppid(slot));
    write_char('\n');
}

static void cmd_orphan(char *arg)
{
    u32 kill_sig = 0;
    long fds[2];
    long child;
    long adopted;
    u32 adopted_pid;
    long sync;
    u32 code = 0;
    char sync_byte = 0;
    char *p = arg ? skip_spaces(arg) : "";

    if (*p != '\0') {
        if (!parse_u32(&p, &kill_sig) || kill_sig == 0 ||
            kill_sig > 31u) {
            write_str("orphan: usage: orphan [child-sig 1..31]\n");
            return;
        }
    }
    if (user_pipe(fds) < 0) {
        write_str("orphan: pipe failed\n");
        return;
    }

    child = user_fork();
    if (child < 0) {
        user_close(fds[0]);
        user_close(fds[1]);
        write_str("orphan: fork failed\n");
        return;
    }
    if (child == 0) {
        long g;

        job_child_signals();
        user_close(fds[0]);
        g = user_fork();
        if (g < 0) {
            write_str("orphan: grandchild fork failed\n");
            user_exit(1);
            for (;;)
                ;
        }
        if (g == 0) {
            user_close(fds[1]);
            user_sleep(1200);
            user_exit(0);
            for (;;)
                ;
        }
        write_str("orphan: child ");
        write_u32((u32)user_getpid());
        write_str(" forked ");
        write_u32((u32)g);
        write_char('\n');
        user_fd_write(fds[1], "x", 1);
        if (kill_sig != 0) {
            user_sleep(1200);
            user_exit(1);
        }
        user_exit(0);
        for (;;)
            ;
    }

    user_close(fds[1]);
    sync = user_fd_read(fds[0], &sync_byte, 1);
    user_close(fds[0]);
    if (sync != 1) {
        write_str("orphan: sync failed\n");
        return;
    }
    if (kill_sig != 0) {
        if (user_kill((long)child, (long)kill_sig) < 0) {
            write_str("orphan: kill child failed\n");
            return;
        }
    }
    if (user_wait(child, (long *)&code) < 0) {
        write_str("orphan: wait child failed\n");
        return;
    }
    write_str("orphan: child ");
    write_u32((u32)child);
    write_wait_code(code);
    write_char('\n');

    adopted = find_thread_by_ppid(1u, (u32)child);
    if (adopted < 0) {
        write_str("orphan: no adopted child\n");
        return;
    }
    adopted_pid = (u32)user_thread_pid(adopted);
    write_str("orphan: adopted ");
    write_u32(adopted_pid);
    write_str(" ppid ");
    write_u32((u32)user_proc_ppid(adopted));
    write_char('\n');
    if (user_kill((long)adopted_pid, SIGINT) < 0) {
        write_str("orphan: kill adopted failed\n");
        return;
    }
    if (user_wait((long)adopted_pid, (long *)&code) < 0) {
        write_str("orphan: wait adopted failed\n");
        return;
    }
    write_str("orphan: adopted ");
    write_u32(adopted_pid);
    write_wait_code(code);
    write_char('\n');
}

static void cmd_sig(void)
{
    u32 pending = (u32)user_sig_pending();
    u32 last = (u32)user_sig_last();

    write_str("sig: pending ");
    write_u32(pending);
    write_str(" last ");
    write_u32(last);
    write_char('\n');
}

static const char *state_name(long state)
{
    switch (state) {
    case 1:
        return "READY";
    case 2:
        return "RUNNING";
    case 3:
        return "BLOCKED";
    case 4:
        return "ZOMBIE";
    case 5:
        return "STOPPED";
    default:
        return "UNUSED";
    }
}

static const char *proc_state_name(long state)
{
    switch (state) {
    case 1:
        return "NEW";
    case 2:
        return "READY";
    case 3:
        return "RUNNING";
    case 4:
        return "BLOCKED";
    case 5:
        return "ZOMBIE";
    case 6:
        return "STOPPED";
    default:
        return "UNUSED";
    }
}

static void cmd_ps(void)
{
    long count = syscall3(SYS_THREAD_COUNT, 0, 0, 0);
    long i;

    write_str("PID TID PRI TSTATE PSTATE BLK\n");
    for (i = 0; i < count; i++) {
        long stat = syscall3(SYS_THREAD_STAT, i, 0, 0);
        long pid = user_thread_pid(i);

        if (stat < 0)
            continue;
        write_u32((u32)pid);
        write_char(' ');
        write_u32((u32)i);
        write_char(' ');
        write_u32((u32)(stat >> 8));
        write_char(' ');
        write_str(state_name(stat & 0xff));
        write_char(' ');
        write_str(proc_state_name(user_proc_state(i)));
        write_char(' ');
        write_u32((u32)user_proc_blocks(i));
        write_char('\n');
    }
}

static void cmd_pid(void)
{
    write_str("pid ");
    write_u32((u32)user_getpid());
    write_char('\n');
}

static void cmd_uptime(void)
{
    long ticks = syscall3(SYS_TICKS, 0, 0, 0);

    write_str("ticks ");
    write_u32((u32)ticks);
    write_str(" (");
    write_u32((u32)(ticks / 100));
    write_str(" s)\n");
}

static void run_command(char *cmd, char *arg, struct shell_job *jobs)
{
    if (streq(cmd, "help")) {
        cmd_help();
    } else if (streq(cmd, "echo")) {
        write_str(arg != 0 ? arg : "");
        write_char('\n');
    } else if (streq(cmd, "uptime")) {
        cmd_uptime();
    } else if (streq(cmd, "ps")) {
        cmd_ps();
    } else if (streq(cmd, "pid")) {
        cmd_pid();
    } else if (streq(cmd, "ls")) {
        cmd_ls();
    } else if (streq(cmd, "cat")) {
        cmd_cat(arg);
    } else if (streq(cmd, "write")) {
        cmd_write(arg);
    } else if (streq(cmd, "cache")) {
        cmd_cache();
    } else if (streq(cmd, "touch")) {
        cmd_touch(arg);
    } else if (streq(cmd, "append")) {
        cmd_append(arg);
    } else if (streq(cmd, "truncate")) {
        cmd_truncate(arg);
    } else if (streq(cmd, "exec")) {
        cmd_exec(arg);
    } else if (streq(cmd, "fork")) {
        cmd_fork();
    } else if (streq(cmd, "spawn")) {
        cmd_spawn(jobs);
    } else if (streq(cmd, "jobs")) {
        cmd_jobs(jobs);
    } else if (streq(cmd, "fg")) {
        cmd_fg(jobs, arg);
    } else if (streq(cmd, "bg")) {
        cmd_bg(jobs, arg);
    } else if (streq(cmd, "kill")) {
        cmd_kill(arg);
    } else if (streq(cmd, "wait")) {
        cmd_wait(arg);
    } else if (streq(cmd, "sig")) {
        cmd_sig();
    } else if (streq(cmd, "ppid")) {
        cmd_ppid(arg);
    } else if (streq(cmd, "orphan")) {
        cmd_orphan(arg);
    } else if (streq(cmd, "sink")) {
        cmd_sink();
    } else if (streq(cmd, "clear")) {
        write_str("\033[2J\033[H");
    } else if (streq(cmd, "exit")) {
        user_exit(0);
    } else {
        write_str("sh: ");
        write_str(cmd);
        write_str(": not found\n");
    }
}

static void run_pipeline(char *left, char *right, struct shell_job *jobs)
{
    char *lcmd;
    char *larg;
    char *rcmd;
    char *rarg;
    long fds[2];
    long pid;
    long saved;
    long reaped;
    long code = 0;

    split_cmd(left, &lcmd, &larg);
    split_cmd(right, &rcmd, &rarg);
    if (*lcmd == '\0' || *rcmd == '\0') {
        write_str("pipe: missing command\n");
        return;
    }
    if (!streq(rcmd, "sink")) {
        write_str("pipe: right side must be sink\n");
        return;
    }
    if (user_pipe(fds) < 0) {
        write_str("pipe: create failed\n");
        return;
    }

    pid = user_fork();
    if (pid < 0) {
        user_close(fds[0]);
        user_close(fds[1]);
        write_str("pipe: fork failed\n");
        return;
    }
    if (pid == 0) {
        job_child_signals();
        user_close(fds[0]);
        if (user_dup2(fds[1], 1) < 0)
            user_exit(9);
        user_close(fds[1]);
        run_command(lcmd, larg, jobs);
        user_exit(0);
    }

    saved = user_dup(0);
    user_close(fds[1]);
    if (saved < 0 || user_dup2(fds[0], 0) < 0) {
        user_close(fds[0]);
        user_wait(pid, &code);
        write_str("pipe: fd setup failed\n");
        return;
    }
    user_close(fds[0]);
    run_command(rcmd, rarg, jobs);
    user_dup2(saved, 0);
    user_close(saved);

    reaped = user_wait(pid, &code);
    if (reaped < 0) {
        write_str("pipe: wait failed\n");
        return;
    }
    write_str("pipe: pid ");
    write_u32((u32)reaped);
    write_str(" code ");
    write_u32((u32)code);
    write_char('\n');
}

static void run_redirect(char *text, char *path, int mode,
                         struct shell_job *jobs)
{
    char *cmd;
    char *arg;
    long saved;
    long fd;
    int target = mode != 0;

    trim_tail(path);
    if (*path == '\0') {
        write_str("redirect: missing path\n");
        return;
    }
    split_cmd(text, &cmd, &arg);
    if (*cmd == '\0') {
        write_str("redirect: missing command\n");
        return;
    }

    saved = user_dup(target);
    if (saved < 0) {
        write_str("redirect: no fd\n");
        return;
    }
    fd = user_open(path, mode == 2 ? FD_WRONLY | FD_APPEND :
                  mode ? FD_WRONLY : FD_RDONLY);
    if (fd < 0) {
        user_close(saved);
        write_str(target ? "redirect: not writable: " :
                           "redirect: not readable: ");
        write_str(path);
        write_char('\n');
        return;
    }
    if (user_dup2(fd, target) < 0) {
        user_close(fd);
        user_close(saved);
        write_str("redirect: dup2 failed\n");
        return;
    }
    user_close(fd);
    run_command(cmd, arg, jobs);
    user_dup2(saved, target);
    user_close(saved);

    write_str(mode == 2 ? "redirect: fd1 >> " :
              target ? "redirect: fd1 -> " : "redirect: fd0 <- ");
    write_str(path);
    write_char('\n');
}

static void shell_job_init(void)
{
    u32 pgid = (u32)user_getpgid(0);

    if (pgid == 0)
        pgid = 1u;
    /*
     * shell 在 fg 子进程停下后要从前台组收回终端，此时 shell 自己是后台；
     * POSIX shell 同样忽略这三个作业控制信号，否则收回动作会被 SIGTTOU
     * 停住。spawn/fork 的子进程会重置回默认动作。
     */
    (void)user_sigaction(SIGTTOU, (user_sighandler)SIG_IGN);
    (void)user_sigaction(SIGTTIN, (user_sighandler)SIG_IGN);
    (void)user_sigaction(SIGTSTP, (user_sighandler)SIG_IGN);
    (void)user_tcsetpgrp(0, (long)pgid);
}

static void user_main(void)
{
    char line[128];
    struct shell_job jobs[SHELL_JOB_MAX];
    long i;

    for (i = 0; i < (long)SHELL_JOB_MAX; i++)
        jobs[i].state = SHELL_JOB_FREE;
    write_str("Fortuna user shell (U-mode)\n");
    shell_job_init();

    for (;;) {
        long len;
        char *cmd;
        char *left;
        char *right;
        char *p;
        char op = 0;

        write_str("fortuna> ");
        len = user_read(line, sizeof(line));
        if (len == 0) {
            write_str("exit\n");
            user_exit(0);
        }
        if (len < 0)
            continue;

        cmd = skip_spaces(line);
        trim_tail(cmd);
        if (*cmd == '\0')
            continue;

        for (p = cmd; *p != '\0'; p++) {
            if (*p == '|' || *p == '>' || *p == '<') {
                op = *p;
                if (op == '>' && p[1] == '>') {
                    op = 'A';
                    p++;
                }
                *p = '\0';
                left = skip_spaces(cmd);
                right = skip_spaces(p + 1);
                trim_tail(left);
                trim_tail(right);
                break;
            }
        }

        if (op != 0) {
            if (*left == '\0' || *right == '\0') {
                write_str("sh: incomplete redirection\n");
                continue;
            }
            if (op == '|')
                run_pipeline(left, right, jobs);
            else
                run_redirect(left, right, op == 'A' ? 2 : op == '>',
                             jobs);
            continue;
        }

        split_cmd(cmd, &cmd, &left);
        run_command(cmd, left, jobs);
    }
}

void user_entry(void) __attribute__((noreturn));

void user_entry(void)
{
    user_main();
    syscall3(SYS_EXIT, 0, 0, 0);
    for (;;)
        ;
}
