#ifndef FORTUNA_SCHED_H
#define FORTUNA_SCHED_H

#include "trap.h"
#include "types.h"

#include "../../common/sched/sched_policy.h"

#define FORTUNA_MAX_THREADS 16u
#define FORTUNA_STACK_SIZE 4096u
/* 达到该优先级的线程进入 RT 类；其余进入 fair 类。 */
#define FORTUNA_RT_PRIORITY 24u

struct process;
struct trap_frame;

enum thread_state {
    THREAD_UNUSED = 0,
    THREAD_READY,
    THREAD_RUNNING,
    THREAD_BLOCKED,
    THREAD_ZOMBIE,
    THREAD_STOPPED
};

struct thread {
    u32 *sp;
    u32 wake_tick;
    struct process *process;
    u8 id;
    u8 priority;
    u8 state;
    u8 reserved;
    sched_entity_t entity;
};

void sched_init(void);
struct thread *thread_create(void (*fn)(void *), void *arg, u8 priority);
struct thread *thread_create_user(u32 entry, u32 user_sp, u8 priority,
                                 struct process *process);
struct thread *thread_fork_user(struct trap_frame *parent,
                                struct process *process, u8 priority);
int sched_release_thread(struct thread *t);
int sched_wake_process(struct process *p);
int sched_stop_process(struct process *p);
int sched_continue_process(struct process *p);
void sched_exit_current(void);

u32 sched_ticks(void);
u32 sched_thread_capacity(void);
int sched_thread_info(u32 index, u8 *priority, u8 *state);
u32 sched_thread_pid(u32 index);
u8 sched_thread_proc_state(u32 index);
u32 sched_thread_proc_blocks(u32 index);
const char *sched_state_name(u8 state);
u32 sched_current_index(void);

void sched_tick(void);
void sched_request(void);
void sched_mark_resched(void);
struct trap_frame *sched_on_trap(struct trap_frame *frame);

void thread_yield(void);
void thread_sleep(u32 ticks);
void thread_exit(void) __attribute__((noreturn));

#endif
