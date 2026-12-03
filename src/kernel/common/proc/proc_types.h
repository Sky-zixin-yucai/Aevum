#ifndef AEVUM_COMMON_PROC_TYPES_H
#define AEVUM_COMMON_PROC_TYPES_H

/*
 * 进程层共享类型的唯一来源。
 *
 * App（S-mode）与 Tiny（M-mode）只在策略上不同：地址空间、fd 载荷、
 * 线程/任务绑定方式。进程身份、状态机、信号位图和进程表属于同一份语义，
 * 必须只有一份定义，否则两个内核会悄悄漂移。
 *
 * 类型名自带 proc_ 前缀，和 geom_i32/sched_u32/rt_u32 一样不依赖各内核的
 * types.h；两侧传进来的 u32 与 proc_u32 是同一底层类型。
 */

typedef unsigned char proc_u8;
typedef unsigned int proc_u32;

_Static_assert(sizeof(proc_u32) == 4u, "proc_u32 must be 32-bit");

#define PROC_SIG_MAX 31u

/* wait 扫描的选项位：与内核侧 WUNTRACED/WCONTINUED 取值保持一致。 */
#define PROC_WAIT_WUNTRACED 0x1u
#define PROC_WAIT_WCONTINUED 0x2u

/*
 * 退出码的“被信号终止”编码：高位标记 + 低 7 位信号号。
 * 普通退出码不置高位；stop/continued 事件码由各内核的 wait ABI 另行定义。
 */
#define PROC_EXIT_SIGNAL_FLAG 0x80000000u
#define PROC_EXIT_STATUS(sig) \
    (PROC_EXIT_SIGNAL_FLAG | ((proc_u32)(sig) & 0x7fu))
#define PROC_EXIT_IS_SIGNAL(code) (((code) & PROC_EXIT_SIGNAL_FLAG) != 0u)
#define PROC_EXIT_SIGNAL(code) ((code) & 0x7fu)
#define PROC_EXIT_CODE(code) ((code) & 0xffu)


#define PROC_SIG_DFL 0u
#define PROC_SIG_IGN 1u

#define PROC_SIGINT 2u
#define PROC_SIGQUIT 3u
#define PROC_SIGKILL 9u
#define PROC_SIGSEGV 11u
#define PROC_SIGPIPE 13u
#define PROC_SIGTERM 15u
#define PROC_SIGCHLD 17u
#define PROC_SIGCONT 18u
#define PROC_SIGSTOP 19u
#define PROC_SIGTSTP 20u
#define PROC_SIGTTIN 21u
#define PROC_SIGTTOU 22u
#define PROC_SIGWINCH 28u

/* sigprocmask 的 how 取值；与 POSIX 序号一致。 */
#define PROC_SIG_BLOCK 0u
#define PROC_SIG_UNBLOCK 1u
#define PROC_SIG_SETMASK 2u

/* 1..31 号信号占 bit 0..30；bit 31 永不使用。 */
#define PROC_SIG_BIT(sig) (1u << ((sig) - 1u))
#define PROC_SIG_SET_MASK 0x7ffffffeu

enum proc_state {
    PROC_STATE_UNUSED = 0,
    PROC_STATE_NEW,
    PROC_STATE_READY,
    PROC_STATE_RUNNING,
    PROC_STATE_BLOCKED,
    PROC_STATE_ZOMBIE,
    PROC_STATE_STOPPED
};

/* 每进程信号状态；App 与 Tiny 都按值内嵌这个结构。 */
struct proc_sig {
    proc_u32 pending;
    proc_u32 blocked;
    proc_u32 last;
    proc_u32 handler[PROC_SIG_MAX + 1u];
    proc_u32 flags[PROC_SIG_MAX + 1u];
    proc_u8 in_handler;
    proc_u8 active_sig;
};

/*
 * 进程身份与生命周期。owner 字段留给内核挂自己的对象（App 的 struct process
 * 就是把它放在首位再扩展），共享层只通过 desc 指针操作。
 */
struct proc_desc {
    proc_u32 pid;
    proc_u32 ppid;
    proc_u32 pgid;
    proc_u32 sid;
    proc_u32 exit_code;
    struct proc_desc *parent;
    proc_u8 state;
    proc_u8 slot;
    proc_u8 stop_sig;
    proc_u8 continued;
};

struct proc_table {
    struct proc_desc *slots;
    proc_u32 cap;
    proc_u32 count;
    proc_u32 next_pid;
    proc_u32 stride; /* 一个宿主槽的字节数；desc 是宿主对象的第一个成员 */
};

/* 共享层唯一的清零原语；freestanding 下不能依赖 memset 符号。 */
static inline void proc_mem_zero(void *dst, proc_u32 len)
{
    proc_u8 *d = (proc_u8 *)dst;

    while (len-- != 0u)
        *d++ = 0u;
}

#endif
