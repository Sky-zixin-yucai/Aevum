#ifndef FORTUNA_PROCESS_H
#define FORTUNA_PROCESS_H

#include "types.h"

#define FORTUNA_MAX_PROCESSES 16u
#define FORTUNA_PID_NONE 0u

enum process_state {
    PROCESS_UNUSED = 0,
    PROCESS_NEW,
    PROCESS_READY,
    PROCESS_RUNNING,
    PROCESS_BLOCKED,
    PROCESS_ZOMBIE
};

/*
 * F001 只放进程身份和状态。
 * 上下文、父子关系、优先级、地址空间都留到后续任务，避免现在塞半成品字段。
 */
struct process {
    u32 pid;
    u8 state;
    u8 slot;
    u16 reserved;
};

void process_system_init(void);

struct process *process_alloc(void);
int process_release(struct process *p);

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
