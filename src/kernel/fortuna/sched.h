#ifndef FORTUNA_SCHED_H
#define FORTUNA_SCHED_H

#include "trap.h"
#include "types.h"

#define FORTUNA_MAX_THREADS 4u
#define FORTUNA_STACK_SIZE 4096u

enum thread_state {
    THREAD_UNUSED = 0,
    THREAD_READY,
    THREAD_RUNNING,
    THREAD_BLOCKED,
    THREAD_ZOMBIE
};

struct thread {
    u32 *sp;
    u32 wake_tick;
    u8 id;
    u8 priority;
    u8 state;
    u8 reserved;
};

void sched_init(void);
struct thread *thread_create(void (*fn)(void *), void *arg, u8 priority);
struct thread *thread_create_user(u32 entry, u32 user_sp, u8 priority);
void sched_exit_current(void);

u32 sched_ticks(void);
u32 sched_thread_capacity(void);
int sched_thread_info(u32 index, u8 *priority, u8 *state);
const char *sched_state_name(u8 state);

void sched_tick(void);
void sched_request(void);
void sched_mark_resched(void);
struct trap_frame *sched_on_trap(struct trap_frame *frame);

void thread_yield(void);
void thread_sleep(u32 ticks);
void thread_exit(void) __attribute__((noreturn));

#endif
