#ifndef FORTUNA_SYSCALL_H
#define FORTUNA_SYSCALL_H

#include "trap.h"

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
/* 事件等待统计：a0 指向两个 u32，依次写入事件唤醒与兜底唤醒次数。 */
#define SYS_SCHED_WAIT_STATS 60u
/*
 * 优先级：a0 = pid（0 表示自己），set 再带 a1 = priority。
 * get 返回 0..23，失败 -1；set 返回 0，越界或无权限 -1。
 * 只有自己和自己直接子进程可被读写，且不接受 >= FORTUNA_RT_PRIORITY。
 */
#define SYS_GETPRIORITY 61u
#define SYS_SETPRIORITY 62u
/*
 * 每进程累计的 CPU 拍数（tick 中断里加）。a0 = pid（0 表示自己），
 * 返回累计拍数，失败 -1。权限与优先级一致：自己或自己直接子进程。
 */
#define SYS_PROC_CPU_TICKS 63u
/*
 * 调度计数：a0 选 0 = 真切换、1 = fair 之间换人、2 = 片耗尽，返回累计值。
 * 只读，用来量化时间片把重选频率压下去多少。
 */
#define SYS_SCHED_STATS 64u

/* 无读端 pipe 写的公开错误码，与 Linux EPIPE 对齐。 */
#define FORTUNA_EPIPE (-32)

void syscall_dispatch(struct trap_frame *frame);

#endif
