#ifndef FORTUNA_PROCESS_H
#define FORTUNA_PROCESS_H

#include "fd.h"
#include "types.h"
#include "vm.h"

#define FORTUNA_MAX_PROCESSES 16u
#define FORTUNA_PID_NONE 0u

struct thread;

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
    struct process *parent;
    struct fd_table fds;
    struct thread *thread;
    struct vm_space vm;
    u8 state;
    u8 slot;
    u8 waiting_child;
    u8 reserved;
};

void process_system_init(void);

struct process *process_alloc(void);
int process_release(struct process *p);
int process_bind_thread(struct process *p, struct thread *t);
int process_set_parent(struct process *child, struct process *parent);
int process_set_exit_code(struct process *p, u32 code);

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
