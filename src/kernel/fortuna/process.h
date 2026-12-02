#ifndef FORTUNA_PROCESS_H
#define FORTUNA_PROCESS_H

#include "fd.h"
#include "types.h"
#include "vm.h"

#define FORTUNA_MAX_PROCESSES 16u
#define FORTUNA_PID_NONE 0u
#define FORTUNA_INIT_PID 1u

#define FORTUNA_SIGINT 2u
#define FORTUNA_SIGKILL 9u
#define FORTUNA_SIGSEGV 11u

/*
 * F003.27：SYS_WAIT 的 a2 选项。默认 0 保持 F003.3 的“只等退出”语义；
 * WUNTRACED 额外报告 STOPPED，WCONTINUED 额外报告一次 SIGCONT 恢复。
 * 事件码用独立高位标记，避免和普通退出码或 0x80000000|sig 混淆。
 */
#define FORTUNA_WAIT_WUNTRACED 1u
#define FORTUNA_WAIT_WCONTINUED 2u
#define FORTUNA_WAIT_STOP_CODE(sig) (0x40000000u | (u32)(sig))
#define FORTUNA_WAIT_CONTINUED_CODE 0x20000000u
#define FORTUNA_SIGPIPE 13u
#define FORTUNA_SIGTERM 15u
#define FORTUNA_SIGCHLD 17u
#define FORTUNA_SIGCONT 18u
#define FORTUNA_SIGSTOP 19u
#define FORTUNA_SIGTSTP 20u
#define FORTUNA_SIGTTIN 21u
#define FORTUNA_SIGTTOU 22u
#define FORTUNA_SIG_MAX 31u
#define FORTUNA_SIG_DFL 0u
#define FORTUNA_SIG_IGN 1u
#define FORTUNA_SIG_BLOCK 0u
#define FORTUNA_SIG_UNBLOCK 1u
#define FORTUNA_SIG_SETMASK 2u
#define FORTUNA_SIGFRAME_MAGIC 0x53494746u
#define FORTUNA_SA_RESTART 0x00000001u
#define FORTUNA_SA_ONSTACK 0x00000002u
#define FORTUNA_SIG_ALT_MIN 256u

struct thread;

/*
 * F003.5：用户信号帧落在用户栈上，magic 用来拒绝任意指针。
 * regs[0..30] 对应 x1..x31，sepc/sstatus 是恢复点。
 * F003.12：restart_pc/restart_a0 是由 handler 打断的阻塞系统调用的
 * 重入点和原始 a0；flags 是该信号注册时的 sigaction flags。
 */
struct signal_frame {
    u32 magic;
    u32 regs[31];
    u32 sepc;
    u32 sstatus;
    u32 restart_pc;
    u32 restart_a0;
    u32 flags;
};

enum process_state {
    PROCESS_UNUSED = 0,
    PROCESS_NEW,
    PROCESS_READY,
    PROCESS_RUNNING,
    PROCESS_BLOCKED,
    PROCESS_ZOMBIE,
    PROCESS_STOPPED
};

/*
 * F003.1：进程描述符持有身份、父子关系、退出码、每进程 fd 表、
 * 绑定线程和一份独立 Sv32 地址空间。
 */
struct process {
    u32 pid;
    u32 pgid;               /* F003.15：进程组 ID；0 只出现在 UNUSED 槽 */
    u32 sid;                /* F003.15：会话 ID，组长进程的 sid 等于 pgrp */
    u32 blocks;             /* 进入 BLOCKED 的累计次数 */
    u32 exit_code;
    u32 pending;            /* F003.3：1..31 号信号的 pending 位图 */
    u32 last_sig;
    u32 sig_blocked;        /* F003.6：1..31 号信号的阻塞位图 */
    u32 sig_handler[FORTUNA_SIG_MAX + 1u]; /* F003.5：按信号号存用户 handler */
    u32 sig_flags[FORTUNA_SIG_MAX + 1u];   /* F003.12：按信号号存 SA_RESTART/SA_ONSTACK */
    u32 restart_pc;         /* F003.12：被打断的 ecall 地址 */
    u32 restart_a0;         /* F003.12：ecall 前的原始 a0 */
    u32 sig_alt_base;       /* F003.13：备用信号栈底 */
    u32 sig_alt_size;       /* F003.13：备用信号栈大小 */
    struct process *parent;
    struct fd_table fds;
    struct thread *thread;
    struct vm_space vm;
    u8 state;
    u8 slot;
    u8 waiting_child;
    u8 stop_sig;            /* F003.27：最近一次停止信号，供 WUNTRACED 报告 */
    u8 continued;           /* F003.27：SIGCONT 恢复事件尚未被 WCONTINUED 取走 */
    u8 in_handler;          /* F003.5：正在用户 handler 里，延迟其他信号 */
    u8 active_sig;          /* F003.12：当前 handler 对应的信号号 */
    u8 restart_valid;       /* F003.12：restart_pc/restart_a0 是否有效 */
    u8 sig_alt_valid;       /* F003.13：是否配置了备用信号栈 */
    u8 sig_alt_active;      /* F003.13：当前 handler 是否正在备用栈上 */
};

void process_system_init(void);

struct process *process_alloc(void);
int process_release(struct process *p);
int process_bind_thread(struct process *p, struct thread *t);
int process_set_parent(struct process *child, struct process *parent);
int process_set_exit_code(struct process *p, u32 code);
int process_signal_can_send(const struct process *sender,
                            const struct process *target);
int process_signal_can_send_group(const struct process *sender,
                                  const struct process *target);
u32 process_getpgid(const struct process *p);
u32 process_getsid(const struct process *p);
int process_setpgid(struct process *p, u32 pgid);
int process_setsid(struct process *p);
int process_group_exists(u32 pgid);
int process_group_in_session(u32 pgid, u32 sid);
int process_session_exists(u32 sid);
int process_signal_send(struct process *p, u32 sig);
u32 process_signal_next(struct process *p);
u32 process_signal_take(struct process *p, u32 set);
u32 process_signal_pending(const struct process *p);
u32 process_signal_last(const struct process *p);
int process_signal_clear(struct process *p, u32 sig);
u32 process_signal_peek(const struct process *p);
u32 process_signal_peek_unblocked(const struct process *p);
u32 process_signal_mask(const struct process *p);
int process_signal_mask_set(struct process *p, u32 how, u32 mask);
int process_sigaction(struct process *p, u32 sig, u32 handler);
int process_sigaction_flags(struct process *p, u32 sig, u32 handler, u32 flags);
u32 process_signal_handler(const struct process *p, u32 sig);
u32 process_signal_flags(const struct process *p, u32 sig);
u32 process_signal_interrupt_pending(const struct process *p);
void process_syscall_restart_record(struct process *p, u32 pc, u32 a0);
int process_syscall_restart_take(struct process *p, u32 *pc, u32 *a0);
void process_syscall_restart_clear(struct process *p);
int process_signal_altstack_set(struct process *p, u32 base, u32 size);
int process_signal_altstack_get(const struct process *p, u32 *base, u32 *size);
int process_signal_altstack_active(const struct process *p);
int process_signal_inherit(struct process *child,
                           const struct process *parent);
int process_signal_reset(struct process *p);
int process_signal_enter(struct process *p, u32 sig);
int process_signal_enter_alt(struct process *p, u32 sig, int on_alt);
int process_signal_leave(struct process *p);
int process_signal_in_handler(const struct process *p);
int process_reparent_children(struct process *parent, struct process *new_parent);
int process_reparent_orphans(struct process *parent);
u32 process_parent_pid(const struct process *p);

struct process *process_find(u32 pid);
struct process *process_at(u32 index);
u32 process_capacity(void);
u32 process_count(void);

struct process *process_current(void);
int process_set_current(struct process *p);
int process_set_state(struct process *p, enum process_state state);
int process_current_set_state(enum process_state state);

const char *process_state_name(enum process_state state);

#endif
