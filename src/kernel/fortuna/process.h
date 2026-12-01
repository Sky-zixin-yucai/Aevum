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
#define FORTUNA_SIGPIPE 13u
#define FORTUNA_SIGTERM 15u
#define FORTUNA_SIGCHLD 17u
#define FORTUNA_SIGSTOP 19u
#define FORTUNA_SIG_MAX 31u
#define FORTUNA_SIG_DFL 0u
#define FORTUNA_SIG_IGN 1u
#define FORTUNA_SIG_BLOCK 0u
#define FORTUNA_SIG_UNBLOCK 1u
#define FORTUNA_SIG_SETMASK 2u
#define FORTUNA_SIGFRAME_MAGIC 0x53494746u

struct thread;

/*
 * F003.5：用户信号帧落在用户栈上，magic 用来拒绝任意指针。
 * regs[0..30] 对应 x1..x31，sepc/sstatus 是恢复点。
 */
struct signal_frame {
    u32 magic;
    u32 regs[31];
    u32 sepc;
    u32 sstatus;
};

enum process_state {
    PROCESS_UNUSED = 0,
    PROCESS_NEW,
    PROCESS_READY,
    PROCESS_RUNNING,
    PROCESS_BLOCKED,
    PROCESS_ZOMBIE
};

/*
 * F003.1：进程描述符持有身份、父子关系、退出码、每进程 fd 表、
 * 绑定线程和一份独立 Sv32 地址空间。
 */
struct process {
    u32 pid;
    u32 blocks;             /* 进入 BLOCKED 的累计次数 */
    u32 exit_code;
    u32 pending;            /* F003.3：1..31 号信号的 pending 位图 */
    u32 last_sig;
    u32 sig_blocked;        /* F003.6：1..31 号信号的阻塞位图 */
    u32 sig_handler[FORTUNA_SIG_MAX + 1u]; /* F003.5：按信号号存用户 handler */
    struct process *parent;
    struct fd_table fds;
    struct thread *thread;
    struct vm_space vm;
    u8 state;
    u8 slot;
    u8 waiting_child;
    u8 in_handler;          /* F003.5：正在用户 handler 里，延迟其他信号 */
};

void process_system_init(void);

struct process *process_alloc(void);
int process_release(struct process *p);
int process_bind_thread(struct process *p, struct thread *t);
int process_set_parent(struct process *child, struct process *parent);
int process_set_exit_code(struct process *p, u32 code);
int process_signal_can_send(const struct process *sender,
                            const struct process *target);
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
u32 process_signal_handler(const struct process *p, u32 sig);
int process_signal_inherit(struct process *child,
                           const struct process *parent);
int process_signal_reset(struct process *p);
int process_signal_enter(struct process *p);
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
