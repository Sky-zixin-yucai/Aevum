#ifndef AEVUM_KERNEL_TASK_H
#define AEVUM_KERNEL_TASK_H

#include "kernel/types.h"

#define TASK_NAME_MAX 15
#define TASK_MAX 16
#define TASK_PRIORITY_MAX 3
/* P13.14：每个任务最多同时持有 3 层 RT 互斥锁。 */
#define TASK_RT_MUTEX_HOLD_MAX 3
/* P11.5：显式 PIT 时间片；100Hz 下 4 tick = 40ms。 */
#define TASK_SLICE_TICKS 4u

enum task_state {
    TASK_UNUSED = 0,
    TASK_READY = 1,
    TASK_RUNNING = 2,
    TASK_BLOCKED = 3,
    TASK_ZOMBIE = 4
};

struct task_struct;
struct address_space;
struct process;
struct irq_frame;
struct rt_mutex;

/* 进程描述符的只读快照；渲染/监视器只能读，不能改任务字段。 */
struct task_info {
    int pid;        /* 调度实体 ID；线程场景下是 TID */
    int tgid;       /* 所属线程组 ID；普通进程等于 pid */
    int state;
    int priority;
    char comm[TASK_NAME_MAX + 1];
    u32 stack_top;
    u32 stack_used;
    u32 switches;
    u32 cpu_ticks;
    u32 exit_code;  /* 线程退出码，thread_join 读取 */
    int detached;   /* 1 表示已 detach，线程退出后自动回收 */
    int kthread;    /* 1 表示 P8 动态内核线程，必须由 kthread_join 回收 */
};

/* 任务模块是 task_struct 字段的唯一写者；调用方只拿不透明句柄。
 * 创建成功返回 0，失败返回失败字段名（例如 "out"/"entry"/"stack"/"slot"）。 */
void task_boot(void);
const char *task_create(int priority, const char *name,
                        void (*entry)(void), u32 stack_top,
                        struct task_struct **out);

/*
 * P8 动态内核线程：入口带一个内核参数，任务带 kthread 标记。
 * 栈顶必须来自 kernel_stack_alloc()；退出后只能由 task_reap_kthread() 回收。
 */
const char *task_create_kernel_arg(int priority, const char *name,
                                   void (*entry)(void *), void *arg,
                                   u32 stack_top, struct task_struct **out);
int task_current_is_kthread(void);
/* 只供 kthread_join 使用：标记当前任务正在等哪个动态内核线程。 */
void task_set_kthread_wait(int tid);
/* 调度器在 kthread 真正转 ZOMBIE 后调用：唤醒 kthread_join 等待者。 */
void task_wake_kthread_waiters(int tid);
int task_reap_kthread(int tid);
/* 超过 grace tick 且没有 joiner 等待的 kthread ZOMBIE；返回回收数量。 */
int task_reap_unjoined_kthread(u32 now, u32 grace);

/* 用户任务：进程表先保留 PID，任务模块只负责把该 PID 变成可调度的 ring3 任务。 */
const char *task_create_user_with_pid(int priority, const char *name, u32 user_eip,
                                      u32 kernel_stack_top,
                                      struct address_space *space,
                                      u32 user_stack_top, struct process *proc,
                                      int pid, struct task_struct **out);

/* fork：复制父进程当前 ring3 中断帧、用户栈和 FPU 状态；子任务 eax=0。 */
const char *task_fork_user(int pid, const char *name, struct irq_frame *frame,
                           u32 kernel_stack_top, struct address_space *space,
                           struct process *proc, struct task_struct **out);

/*
 * P7.1 线程：新任务和同组线程共享 AS/fd/信号资源，但使用自己的内核栈、
 * 用户栈、FPU 和 TID。user_eip 是 ring3 入口，arg 从 eax 传给入口。
 */
const char *task_create_thread_user(int tid, const char *name,
                                    struct process *proc,
                                    struct address_space *space, u32 user_eip,
                                    u32 kernel_stack_top, u32 user_stack_top,
                                    u32 arg, struct task_struct **out);

/* 线程组观测/回收：线程任务不属于独立 process，不能走 task_reap()。 */
int task_process_live_threads(const struct process *proc);
int task_process_thread_count(const struct process *proc);
int task_snapshot_process(const struct process *proc, struct task_info *out);
int task_thread_snapshot(const struct process *proc, int tid,
                         struct task_info *out);
/* P7.2：detached 线程退出后由调度器延后回收，不能再被 join。 */
int task_detach_thread(struct process *proc, int tid);
int task_reap_thread(struct process *proc, int tid);
int task_release_process_threads(struct process *proc);
/* 线程组整体退出时，把除当前线程外的活线程标 ZOMBIE；栈由 process_reap 回收。 */
void task_terminate_threads(struct process *proc, int except_tid);
void task_set_current_exit_code(u32 code);

/* PID 由进程/任务共用；进程表保留 PID 后，任务创建不再二次分配。 */
int task_pid_reserve(void);
int task_pid_reserve_hint(int pid);
void task_pid_release(int pid);

/* 用户 ZOMBIE 由 process_wait/reaper 回收：清任务槽但不释放 PID/地址空间。 */
int task_release_slot(int pid);
void task_exit(void) __attribute__((noreturn));
int task_current_pid(void);
int task_pid_of(struct task_struct *task);
struct process *task_process_current(void);
struct process *task_process_of(struct task_struct *task);
/*
 * exec 更换地址空间时，任务持有的 space 指针必须一起换。
 * 只允许 process 模块调用；CR3 切换由 address_space 负责。
 */
void task_set_space(struct task_struct *task, struct address_space *space);
int task_pid_used(void);
int task_pid_capacity(void);
/* 任务槽是独立于 PID 的静态池：ZOMBIE 仍占槽，回收后立即归还。 */
int task_slot_used(void);
int task_slot_capacity(void);
struct task_struct *task_current(void);

/* 状态标签的唯一映射：渲染层不要再各写一份 switch。 */
char task_state_char(int state);
const char *task_state_name(int state);

/* 从启动线程切入第一个任务；成功后不返回。 */
void task_start(struct task_struct *first) __attribute__((noreturn));

/* 主动让出：进入 int 0x40，与 PIT IRQ0 共用 task.c 的同一个调度入口。
 * 成功返回 0，失败返回失败字段名。 */
const char *task_yield(void);
/* 等待轮询专用：先记 vruntime 再切走，避免低 vruntime 饿死被等任务。 */
const char *task_yield_wait(void);

/* 阻塞/唤醒：阻塞时切走；另一个任务 task_wake(pid) 置 READY 后，本调用才返回。 */
const char *task_block(void);
const char *task_wake(int pid);
/*
 * P7.5：在关中断的临界区里重查 ready(ctx)，仍不满足才把当前任务置 BLOCKED
 * 并切走。check 返回非 0 表示“条件已满足，不要阻塞”，函数返回 0；
 * 真正阻塞并被唤醒后返回 1；状态或调度失败返回 -1。
 * P11.7：条件不满足且当前进程有 pending signal 时返回 2（EINTR）。
 * 这样 wait/join 的“重查”和“进入 BLOCKED”之间不会丢唤醒。
 */
typedef int (*task_block_check_t)(void *ctx);

/*
 * P11.3：对象等待队列的逻辑成员集。真正的 BLOCKED 成员由
 * task_struct.waitq 指向这里，调度器仍是 16 槽扫描。
 * P11.6：队列只保存票据分配器；每个等待者拿一个单调票据，定向唤醒取
 * 最小票据。成员仍不挂链，FIFO 顺序靠 16 槽扫描比较票据实现。
 * P13.12：priority=1 时定向唤醒改为先取有效优先级最高者，同优先级再按
 * 票据 FIFO；pipe/console 保持 priority=0 的原 FIFO 语义。
 */
struct wait_queue {
    u32 next_ticket;
    u32 wakes;
    u8 priority;
    u8 pad[3];
};
void wait_queue_init(struct wait_queue *q);
/* P13.12：切换等待队列的唤醒选序；0=FIFO，非 0=有效优先级优先。 */
void wait_queue_set_priority(struct wait_queue *q, int priority);
/* P11.6/P13.12：按队列选序唤醒一个等待者；没有等待者时不计唤醒。 */
void wait_queue_wake_one(struct wait_queue *q);
/* P13.12：当前该队列的 BLOCKED 成员数，夹具用来确认并发排队深度。 */
u32 wait_queue_depth(struct wait_queue *q);
/* 关闭/EOF 等终止条件仍广播所有等待者。 */
void wait_queue_wake_all(struct wait_queue *q);
/*
 * P11.3：加入对象等待队列并按 tick 超时阻塞。ready 为 NULL 时只看超时。
 * 返回 0 条件满足、1 超时、2 pending signal（EINTR）、-1 状态/调度失败；
 * ticks=0 只查询一次。
 */
int task_block_on(struct wait_queue *q, task_block_check_t ready,
                  void *ctx, u32 ticks);
void task_io_stats(u32 *blocks, u32 *wakes, u32 *timeouts);
/*
 * P11.6：对象等待队列的 FIFO 观测。blocks 是首次进入阻塞的任务数，
 * wake_one 是有等待者被定向唤醒的次数，wake_all 是有等待者被广播唤醒的
 * 次数，max_depth 是任一队列同时阻塞过的最大深度。
 */
void task_wq_stats(u32 *blocks, u32 *wake_one, u32 *wake_all, u32 *max_depth);
/* P11.7：被 pending signal 打断的阻塞总次数。 */
u32 task_eintr_total(void);

/*
 * P11.4：idle 停机。idle_task 只在没有其它 READY 任务时参与选择；
 * 被选中后执行 sti; hlt，并由 task_note_idle_hlt() 记账。
 */
void task_set_idle_task(struct task_struct *task);
void task_note_idle_hlt(void);
u32 task_idle_hlt_total(void);
/*
 * B 键阻塞/唤醒演示：P11.4 之后 idle 不再参与普通竞争，必须显式让调度器
 * 选中它一次，proc_idle() 才有机会执行 task_block()。
 */
void task_force_idle_demo(void);

/*
 * P11.5：显式时间片。IRQ0 只在 slice_left 归零时重选任务；片未尽的
 * tick 只做 cpu_ticks/vruntime 记账并返回当前帧。quantum 返回每片 tick
 * 数，expires 返回片到期次数，defers 返回“片未尽、跳过重选”的 tick 数。
 */
void task_slice_stats(u32 *quantum, u32 *expires, u32 *defers);

int task_block_until(task_block_check_t ready, void *ctx);
/*
 * P11.1：带 PIT tick 超时的阻塞。返回 0 表示条件已满足，1 表示超时，
 * 2 表示 pending signal（EINTR），-1 表示状态/调度失败。ready 为 NULL 时等价于纯 sleep。
 * ticks=0 只做一次条件查询，不进入 BLOCKED。
 */
int task_block_until_timeout(task_block_check_t ready, void *ctx, u32 ticks);
/* P11.1：按 100 Hz PIT tick 睡眠；0 立即返回，成功返回 0，EINTR 返回 -3。 */
int task_sleep_ticks(u32 ticks);
void task_timer_stats(u32 *sleep_blocks, u32 *sleep_wakes, u32 *timeouts);
/*
 * P11.2：按 TID 读写调度优先级。tid=0 表示当前任务；0 最高、3 最低。
 * get 成功返回 0..3，失败 -1；set 成功返回 0，失败 -1。
 * 用户态只能操作 user 任务，不能改 control/render/idle；ZOMBIE 不接受 set。
 */
int task_priority_get(int tid);
int task_priority_set(int tid, int priority);
/*
 * P13.5/P13.6：RT 优先级继承/天花板后端。boost 只对单个 RT owner 生效，可
 * 重复调用取最高等待者或天花板；restore 在 owner 最外层解锁后恢复
 * base_priority。多锁链式提升由下面的 boost_chain 负责。
 * 返回 1 表示状态发生变化，0 表示不需要/不可提升。
 */
int task_rt_mutex_boost(struct task_struct *task, int priority);
int task_rt_mutex_restore(struct task_struct *task);

/*
 * P13.7：多锁持锁栈与 PI 链。
 * hold/unhold 必须按 LIFO 成对调用；unhold 只在栈顶匹配时成功。
 * boost_chain 先提升 task 本身，再沿 task->pi_blocked_on 提升至多 2 层。
 * 返回本次链上调用提升的次数（0..2），不区分优先级是否真的变化。
 */
int task_rt_mutex_hold(struct task_struct *task, struct rt_mutex *m);
int task_rt_mutex_unhold(struct task_struct *task, struct rt_mutex *m);
int task_rt_mutex_held_depth(struct task_struct *task);
void task_rt_mutex_set_blocked_on(struct task_struct *task, struct rt_mutex *m);
int task_rt_mutex_boost_chain(struct task_struct *task, int priority, int depth);
/* 唤醒同组所有 BLOCKED 任务；用于 wait/join 的退出通知。 */
void task_wake_process(struct process *proc);

/*
 * 统一的当前任务状态入口：
 * TASK_RUNNING 无副作用；TASK_READY 等价 yield；TASK_BLOCKED 等价 block；
 * TASK_ZOMBIE 不返回。非 RUNNING 的当前任务或其他状态返回 "state"。
 */
const char *task_set_current_state(int state);

/* 监视器接口：按槽位读任务快照；返回 0 表示该槽未使用。 */
int task_snapshot(int slot, struct task_info *out);
int task_snapshot_pid(int pid, struct task_info *out);
int task_trace_len(void);
u32 task_trace_pid(int index);
u32 task_switch_total(void);
u32 task_preempt_total(void);
u32 task_cpu_total(void);
/* 单调 PIT tick 计数（100 Hz），只统计 IRQ0，不把 int 0x40 yield 算进去。 */
u32 task_tick_total(void);

/* RT-0b：把一个任务登记为唤醒探针；只记录 timer 到期唤醒的 TSC，不参与调度。 */
void task_rt_probe_set(struct task_struct *task);
void task_rt_probe_clear(void);
u32 task_rt_probe_wake_tsc(void);

/* RT-1：最小 RT 类标记；RT 任务优先于 fair 任务，不参与权重竞争。 */
void task_set_rt(struct task_struct *task);
u32 task_wake_resched_total(void);
/* P13.1：只读队列不变量审计；Q 页和 RT bench 共用，0 表示结构一致。 */
u32 task_rt_queue_audit(void);
/* P13.1：Q 页只读队列快照；head/tail 返回任务槽，-1 表示空。 */
u32 task_rt_queue_mask(void);
int task_rt_queue_head(int prio);
int task_rt_queue_tail(int prio);
u32 task_rt_queue_count(int prio);
u32 task_rt_queue_total(void);
/* 按 TID 把动态 kthread 转成 RT 类，供 Q 页 FIFO 探针使用；失败 -1。 */
int task_set_rt_tid(int tid);
/* P13.1：RT bench 的 task_pick_next() TSC 周期统计；普通构建恒为 0。 */
u32 task_pick_cycles_max(void);
u32 task_pick_cycles_avg(void);
u32 task_pick_cycles_count(void);
void task_pick_cycles_reset(void);

/*
 * RT-2：CBS 预算。budget_cycles 是每周期可消费的 TSC 周期，period_ticks
 * 是补满周期（100Hz 下 10ms=1 tick）。预算耗尽后任务 throttle 到下一个
 * period_ticks 边界；调用 task_rt_budget_begin() 进入新周期。
 */
void task_set_rt_budget(struct task_struct *task, u32 budget_cycles,
                        u32 period_ticks);
void task_rt_budget_begin(void);
/* 控制工作结束：把本段运行时间结清，后续统计/睡眠不再消费预算。 */
void task_rt_budget_end(void);
/* 预算到期中断调用：只对当前 RUNNING 的 RT 任务记账并返回 1 表示超预算。 */
int task_rt_budget_expire(void);
/* P13.2：定时器硬截断点。即使 TSC 账本还剩一点，也立即 throttle 并摘链。 */
int task_rt_budget_force_expire(void);
/* 每个 PIT tick 调用：到期后补满被 throttle 的 RT 任务。 */
void task_rt_budget_tick(u32 now_tick);
u32 task_rt_budget_overrun_total(void);
u32 task_rt_budget_throttle_total(void);
/* P13.3：硬截断次数，以及本次作业截断后实际执行的 TSC 周期。 */
u32 task_rt_budget_preempt_total(void);
u32 task_rt_budget_after_cut_cycles(void);

#endif
