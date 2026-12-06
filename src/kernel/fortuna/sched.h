#ifndef FORTUNA_SCHED_H
#define FORTUNA_SCHED_H

#include "trap.h"
#include "types.h"

#include "../../common/sched/sched_policy.h"

#define FORTUNA_MAX_THREADS 16u
#define FORTUNA_STACK_SIZE 4096u
/* 达到该优先级的线程进入 RT 类；其余进入 fair 类。 */
#define FORTUNA_RT_PRIORITY 24u
/*
 * fair 类一次上 CPU 的额度，4 拍 = 40 ms（时基 100 Hz）。
 * RT 类按优先级抢占，不计片；片只决定两个 fair 线程之间多久换一次人。
 */
#define SCHED_SLICE_TICKS 4u

/*
 * 事件等待：进程阻塞在某对象上，由对象状态变化唤醒。
 * wait_kind 为 NONE 表示不在事件等待（普通睡眠或就绪）。
 * 兜底拍数是单核上必须的：从“检查完条件”到“真正睡下”之间有一条缝，
 * 中断里到达的事件会丢；丢了只是晚 SCHED_WAIT_TIMEOUT 拍重查，不会死等。
 */
#define SCHED_WAIT_NONE 0u
#define SCHED_WAIT_PIPE_READ 1u
#define SCHED_WAIT_PIPE_WRITE 2u
#define SCHED_WAIT_TTY_READ 3u
#define SCHED_WAIT_TIMEOUT 20u
/*
 * 控制台的读等待由 UART RX 中断唤醒，中断本身可靠，兜底只用来防死锁，
 * 所以拉长到 2 s：空闲时不再每 200 ms 空转一次。
 */
#define SCHED_WAIT_TTY_TIMEOUT 200u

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
    u8 slice_left;      /* fair 类剩余片；RT 类不使用 */
    sched_entity_t entity;
};

void sched_init(void);
struct thread *thread_create(void (*fn)(void *), void *arg, u8 priority);
struct thread *thread_create_user(u32 entry, u32 user_sp, u8 priority,
                                 struct process *process);
struct thread *thread_fork_user(struct trap_frame *parent,
                                struct process *process, u8 priority);
int sched_release_thread(struct thread *t);
/*
 * 改/读线程优先级。改的口子只给 0..FORTUNA_RT_PRIORITY-1，普通进程不能
 * 自己升进 RT 类。返回值 0 成功，-1 表示目标无效或越界。
 */
int sched_set_priority(struct process *p, u8 priority);
int sched_get_priority(struct process *p, u8 *out);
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

/*
 * 阻塞当前进程直到 obj 上发生 kind 事件，或 max_ticks 拍兜底到期。
 * 只能由当前线程对自己的进程调用；唤醒后条件要由调用方重新检查。
 */
int sched_block_on(struct process *p, u32 kind, const void *obj,
                   u32 max_ticks);
/* 唤醒所有阻塞在 (kind, obj) 上的进程，返回唤醒个数。 */
u32 sched_wake_waiters(u32 kind, const void *obj);
/* 事件唤醒 / 兜底唤醒的累计次数，用来验证那条缝是否还在。 */
void sched_wake_stats(u32 *event, u32 *timeout);
/* 时间片的三个计数：真切换、fair 之间换人、片耗尽。 */
void sched_stats(u32 *switches, u32 *fair_switches, u32 *slices,
                u32 *wake_preempts, u32 *tick_wakes);

#endif
