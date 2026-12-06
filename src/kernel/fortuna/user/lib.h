#ifndef FORTUNA_USER_LIB_H
#define FORTUNA_USER_LIB_H

#include "types.h"
#include "termios.h"

#define SYS_WRITE 1u
#define SYS_EXIT 2u
#define SYS_READ 3u
#define SYS_VFS_COUNT 4u
#define SYS_VFS_INFO 5u
#define SYS_VFS_OPEN 6u
#define SYS_VFS_READ 7u
#define SYS_TICKS 8u
#define SYS_THREAD_COUNT 9u
#define SYS_THREAD_STAT 10u
#define SYS_EXEC 11u
#define SYS_VFS_WRITE 12u
#define SYS_BLOCK_STAT 13u
#define SYS_VFS_CREATE 14u
#define SYS_VFS_APPEND 15u
#define SYS_VFS_TRUNCATE 16u
#define SYS_OPEN 17u
#define SYS_CLOSE 18u
#define SYS_FD_READ 19u
#define SYS_FD_WRITE 20u
#define SYS_FD_SEEK 21u
#define SYS_GETPID 22u
#define SYS_THREAD_PID 23u
#define SYS_PROC_STATE 24u
#define SYS_PROC_BLOCKS 25u
#define SYS_FORK 26u
#define SYS_WAIT 27u
#define SYS_PIPE 28u
#define SYS_DUP 29u
#define SYS_DUP2 30u
#define SYS_PIPE_COUNT 31u
#define SYS_KILL 32u
#define SYS_SIG_PENDING 33u
#define SYS_SIG_LAST 34u
#define SYS_SLEEP 35u
#define SYS_PROC_PPID 36u
#define SYS_SIGACTION 37u
#define SYS_SIGRETURN 38u
#define SYS_SIGPROCMASK 39u
#define SYS_SIGSUSPEND 40u
#define SYS_SIGPENDING 41u
#define SYS_SIGWAIT 42u
#define SYS_SIGACTION_FLAGS 43u
#define SYS_SIGALTSTACK 44u
#define SYS_GETPGID 45u
#define SYS_SETPGID 46u
#define SYS_GETSID 47u
#define SYS_SETSID 48u
#define SYS_VFS_REMOVE 49u
#define SYS_VFS_RENAME 50u
#define SYS_TCGETPGRP 51u
#define SYS_TCSETPGRP 52u
#define SYS_IOCTL 53u
#define SYS_BT_CONNECT 54u
#define SYS_BT_DISCONNECT 55u
#define SYS_BT_STATE 56u
#define SYS_NOTIFY 57u
#define SYS_BT_AUDIO 58u
#define SYS_BT_AUDIO_STATE 59u
#define SYS_SCHED_WAIT_STATS 60u
#define SYS_GETPRIORITY 61u
#define SYS_SETPRIORITY 62u
#define SYS_PROC_CPU_TICKS 63u
#define SYS_SCHED_STATS 64u

#define SIGINT 2u
#define SIGQUIT 3u
#define SIGKILL 9u
#define SIGSEGV 11u
#define SIGPIPE 13u
#define SIGTERM 15u
#define SIGCHLD 17u
#define SIGCONT 18u
#define SIGSTOP 19u
#define SIGTSTP 20u
#define SIGTTIN 21u
#define SIGTTOU 22u
#define SIGWINCH 28u
#define SIG_DFL 0u
#define SIG_IGN 1u
#define SIG_BLOCK 0u
#define SIG_UNBLOCK 1u
#define SIG_SETMASK 2u
#define SA_RESTART 1u
#define SA_ONSTACK 2u

/*
 * F003.27：SYS_WAIT 的第三个参数。默认 0 只等退出；WUNTRACED 让 STOPPED
 * 也返回，WCONTINUED 让一次 SIGCONT 恢复返回。事件码使用独立高位：
 * stop = 0x40000000|sig，continue = 0x20000000。
 */
#define WAIT_WUNTRACED 1u
#define WAIT_WCONTINUED 2u
#define WAIT_STOP_CODE(sig) (0x40000000u | (u32)(sig))
#define WAIT_CONTINUED_CODE 0x20000000u
#define WAIT_IS_STOPPED(code) (((code) & 0xff000000u) == 0x40000000u)
#define WAIT_IS_CONTINUED(code) ((code) == 0x20000000u)

/* 无读端 pipe 写且 SIGPIPE 被忽略或屏蔽时的返回码。 */
#define EPIPE (-32)

struct user_sigframe {
    u32 magic;
    u32 regs[31];
    u32 sepc;
    u32 sstatus;
    u32 restart_pc;
    u32 restart_a0;
    u32 flags;
};

#define FD_RDONLY 0u
#define FD_WRONLY 1u
#define FD_RDWR 2u
#define FD_APPEND 4u

static inline long syscall4(long number, long a0, long a1, long a2, long a3)
{
    register long r_a0 __asm__("a0") = a0;
    register long r_a1 __asm__("a1") = a1;
    register long r_a2 __asm__("a2") = a2;
    register long r_a3 __asm__("a3") = a3;
    register long r_a7 __asm__("a7") = number;

    __asm__ volatile("ecall"
                     : "+r"(r_a0)
                     : "r"(r_a1), "r"(r_a2), "r"(r_a3), "r"(r_a7)
                     : "memory");
    return r_a0;
}

static inline long syscall3(long number, long a0, long a1, long a2)
{
    register long r_a0 __asm__("a0") = a0;
    register long r_a1 __asm__("a1") = a1;
    register long r_a2 __asm__("a2") = a2;
    register long r_a7 __asm__("a7") = number;

    __asm__ volatile("ecall"
                     : "+r"(r_a0)
                     : "r"(r_a1), "r"(r_a2), "r"(r_a7)
                     : "memory");
    return r_a0;
}

static inline void user_write(const char *s, u32 len)
{
    syscall3(SYS_WRITE, (long)s, (long)len, 0);
}

static inline void user_puts(const char *s)
{
    u32 n = 0;

    while (s[n] != '\0')
        n++;
    user_write(s, n);
}

static inline long user_read(char *buf, u32 cap)
{
    return syscall3(SYS_READ, (long)buf, (long)cap, 0);
}

static inline void user_exit(long code)
{
    syscall3(SYS_EXIT, code, 0, 0);
}

static inline long user_exec(const char *path)
{
    return syscall3(SYS_EXEC, (long)path, 0, 0);
}

static inline long user_vfs_write(long index, long offset, const void *buf,
                                  u32 len)
{
    return syscall4(SYS_VFS_WRITE, index, offset, (long)buf, (long)len);
}

static inline long user_block_stat(long which)
{
    return syscall3(SYS_BLOCK_STAT, which, 0, 0);
}

static inline long user_vfs_create(const char *path)
{
    return syscall3(SYS_VFS_CREATE, (long)path, 0, 0);
}

static inline long user_vfs_remove(const char *path)
{
    return syscall3(SYS_VFS_REMOVE, (long)path, 0, 0);
}

static inline long user_vfs_rename(const char *old_path, const char *new_path)
{
    return syscall3(SYS_VFS_RENAME, (long)old_path, (long)new_path, 0);
}

static inline long user_vfs_append(long index, const void *buf, u32 len)
{
    return syscall4(SYS_VFS_APPEND, index, (long)buf, (long)len, 0);
}

static inline long user_vfs_truncate(long index, u32 size)
{
    return syscall3(SYS_VFS_TRUNCATE, index, (long)size, 0);
}

static inline long user_open(const char *path, u32 flags)
{
    return syscall3(SYS_OPEN, (long)path, (long)flags, 0);
}

static inline long user_close(long fd)
{
    return syscall3(SYS_CLOSE, fd, 0, 0);
}

static inline long user_fd_read(long fd, void *buf, u32 len)
{
    return syscall3(SYS_FD_READ, fd, (long)buf, (long)len);
}

static inline long user_fd_write(long fd, const void *buf, u32 len)
{
    return syscall3(SYS_FD_WRITE, fd, (long)buf, (long)len);
}

static inline long user_fd_seek(long fd, u32 offset)
{
    return syscall3(SYS_FD_SEEK, fd, (long)offset, 0);
}

static inline long user_getpid(void)
{
    return syscall3(SYS_GETPID, 0, 0, 0);
}

static inline long user_thread_pid(long index)
{
    return syscall3(SYS_THREAD_PID, index, 0, 0);
}

static inline long user_proc_state(long index)
{
    return syscall3(SYS_PROC_STATE, index, 0, 0);
}

static inline long user_proc_blocks(long index)
{
    return syscall3(SYS_PROC_BLOCKS, index, 0, 0);
}

static inline long user_getpgid(long pid)
{
    return syscall3(SYS_GETPGID, pid, 0, 0);
}

static inline long user_setpgid(long pid, long pgid)
{
    return syscall3(SYS_SETPGID, pid, pgid, 0);
}

static inline long user_getsid(long pid)
{
    return syscall3(SYS_GETSID, pid, 0, 0);
}

static inline long user_setsid(void)
{
    return syscall3(SYS_SETSID, 0, 0, 0);
}

static inline long user_tcgetpgrp(long fd)
{
    return syscall3(SYS_TCGETPGRP, fd, 0, 0);
}

static inline long user_tcsetpgrp(long fd, long pgid)
{
    return syscall3(SYS_TCSETPGRP, fd, pgid, 0);
}

static inline long user_ioctl(long fd, unsigned long request, void *arg)
{
    return syscall3(SYS_IOCTL, fd, (long)request, (long)arg);
}

static inline long user_bt_connect(const unsigned char *addr)
{
    return syscall3(SYS_BT_CONNECT, (long)addr, 0, 0);
}

static inline long user_bt_disconnect(void)
{
    return syscall3(SYS_BT_DISCONNECT, 0, 0, 0);
}

static inline long user_bt_state(void)
{
    return syscall3(SYS_BT_STATE, 0, 0, 0);
}

static inline long user_bt_audio(long on)
{
    return syscall3(SYS_BT_AUDIO, on, 0, 0);
}

static inline long user_bt_audio_state(void)
{
    return syscall3(SYS_BT_AUDIO_STATE, 0, 0, 0);
}

static inline long user_notify(const char *text, unsigned long len)
{
    return syscall3(SYS_NOTIFY, (long)text, (long)len, 0);
}

static inline long user_fork(void)
{
    return syscall3(SYS_FORK, 0, 0, 0);
}

static inline long user_wait(long pid, long *code)
{
    return syscall3(SYS_WAIT, pid, (long)code, 0);
}

static inline long user_wait_options(long pid, long *code, long options)
{
    return syscall3(SYS_WAIT, pid, (long)code, options);
}

static inline long user_pipe(long *fds)
{
    return syscall3(SYS_PIPE, (long)fds, 0, 0);
}

/* out[0] 事件唤醒次数，out[1] 兜底唤醒次数，内核累计值。 */
static inline long user_sched_wait_stats(u32 *out)
{
    return syscall3(SYS_SCHED_WAIT_STATS, (long)out, 0, 0);
}

static inline long user_dup(long fd)
{
    return syscall3(SYS_DUP, fd, 0, 0);
}

static inline long user_dup2(long fd, long newfd)
{
    return syscall3(SYS_DUP2, fd, newfd, 0);
}

static inline long user_pipe_count(void)
{
    return syscall3(SYS_PIPE_COUNT, 0, 0, 0);
}

static inline long user_kill(long pid, long sig)
{
    return syscall3(SYS_KILL, pid, sig, 0);
}

static inline long user_sig_pending(void)
{
    return syscall3(SYS_SIG_PENDING, 0, 0, 0);
}

static inline long user_sig_last(void)
{
    return syscall3(SYS_SIG_LAST, 0, 0, 0);
}

static inline long user_sleep(long ticks)
{
    return syscall3(SYS_SLEEP, ticks, 0, 0);
}

static inline long user_ticks(void)
{
    return syscall3(SYS_TICKS, 0, 0, 0);
}

/* 目标进程累计在 CPU 上跑过的拍数；pid 传 0 表示自己。 */
static inline long user_proc_cpu_ticks(long pid)
{
    return syscall3(SYS_PROC_CPU_TICKS, pid, 0, 0);
}

/* which：0 = 真切换、1 = fair 之间换人、2 = 片耗尽。 */
static inline long user_sched_stats(long which)
{
    return syscall3(SYS_SCHED_STATS, which, 0, 0);
}

static inline long user_proc_ppid(long index)
{
    return syscall3(SYS_PROC_PPID, index, 0, 0);
}

typedef void (*user_sighandler)(long sig, struct user_sigframe *frame);

static inline long user_sigaction(long sig, user_sighandler handler)
{
    return syscall3(SYS_SIGACTION, sig, (long)handler, 0);
}

static inline long user_sigaction_flags(long sig, user_sighandler handler,
                                        u32 flags)
{
    return syscall3(SYS_SIGACTION_FLAGS, sig, (long)handler, (long)flags);
}

static inline long user_sigreturn(struct user_sigframe *frame)
{
    return syscall3(SYS_SIGRETURN, (long)frame, 0, 0);
}

static inline long user_sigaltstack(u32 base, u32 size, u32 *oldp)
{
    return syscall3(SYS_SIGALTSTACK, (long)base, (long)size, (long)oldp);
}

static inline long user_sigprocmask(long how, u32 mask, u32 *oldp)
{
    return syscall3(SYS_SIGPROCMASK, how, (long)mask, (long)oldp);
}

static inline long user_sigsuspend(u32 mask)
{
    return syscall3(SYS_SIGSUSPEND, (long)mask, 0, 0);
}

static inline long user_sigpending(u32 *set)
{
    return syscall3(SYS_SIGPENDING, (long)set, 0, 0);
}

static inline long user_sigwait(u32 set, u32 *sig)
{
    return syscall3(SYS_SIGWAIT, (long)set, (long)sig, 0);
}

/* pid 传 0 表示自己；只有自己和自己直接子进程可读可改。 */
static inline long user_getpriority(long pid)
{
    return syscall3(SYS_GETPRIORITY, pid, 0, 0);
}

static inline long user_setpriority(long pid, long priority)
{
    return syscall3(SYS_SETPRIORITY, pid, priority, 0);
}

#endif
