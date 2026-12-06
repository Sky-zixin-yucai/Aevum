#include "sched.h"

#include "process.h"
#include "vm.h"

/* 单核 P0：静态线程表和栈，不做堆分配。 */
static u8 stacks[FORTUNA_MAX_THREADS][FORTUNA_STACK_SIZE]
    __attribute__((aligned(16)));
static struct thread threads[FORTUNA_MAX_THREADS];
static struct thread boot_thread;
static struct thread *current_thread;
static struct thread *idle_thread;
static volatile u32 ticks;
static volatile int need_resched;
static u32 wake_event_count;
static u32 wake_timeout_count;
static sched_policy_t policy;
static sched_entity_t *entity_ptr[SCHED_POLICY_MAX];
static struct thread *entity_thread[SCHED_POLICY_MAX];

#define SSTATUS_SPP (1u << 8)
#define SSTATUS_SPIE (1u << 5)
#define SSTATUS_SUM (1u << 18)
#define SSTATUS_SIE (1u << 1)
#define SIP_SSIP (1u << 1)

#ifdef FORTUNA_RENODE
extern int timer_irq_present(void);
#endif

static void idle_main(void *arg)
{
    (void)arg;
    for (;;)
        __asm__ volatile("wfi");
}

static void thread_trampoline(void (*fn)(void *), void *arg)
{
    fn(arg);
    thread_exit();
}

static void memzero(void *ptr, u32 size)
{
    u8 *p = (u8 *)ptr;

    while (size != 0) {
        *p++ = 0;
        size--;
    }
}

static void memcopy(void *dst, const void *src, u32 size)
{
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;

    while (size != 0) {
        *d++ = *s++;
        size--;
    }
}

static struct thread *thread_slot(void)
{
    u32 i;

    for (i = 0; i < FORTUNA_MAX_THREADS; i++) {
        if (threads[i].state == THREAD_UNUSED)
            return &threads[i];
    }
    return 0;
}

/*
 * trap 入口会清 sstatus.SIE。内核线程主动等待前必须重新打开中断，
 * 否则 wfi 等不到定时器，也无法从系统调用里被唤醒。
 */
static void wait_interrupt(void)
{
    __asm__ volatile("csrs sstatus, %0" : : "r"(SSTATUS_SIE) : "memory");
    __asm__ volatile("wfi");
}

/*
 * 睡眠/让出不能再用 wfi：如果中断正好落在 wfi 上，sepc 会指回 wfi，
 * sret 后重新执行 wfi，就会白等一个 tick。这里开中断后自旋，条件由
 * 调度器在本线程被重新置 RUNNING 时满足。
 */
static void wait_running(void)
{
    __asm__ volatile("csrs sstatus, %0" : : "r"(SSTATUS_SIE) : "memory");
    while (current_thread->state != THREAD_RUNNING)
        __asm__ volatile("nop");
}

static struct thread *pick_next(void)
{
    sched_entity_t *entity = sched_policy_pick(&policy);

    if (entity != 0)
        return entity_thread[entity->id];
    return idle_thread;
}

static int is_table_thread(const struct thread *t)
{
    return t >= &threads[0] && t < &threads[FORTUNA_MAX_THREADS];
}

static void set_thread_state(struct thread *t, u8 state)
{
    enum process_state pstate;

    if (t == 0)
        return;

    t->state = state;
    if (is_table_thread(t)) {
        switch (state) {
        case THREAD_READY:
            sched_policy_make_ready(&policy, &t->entity);
            break;
        case THREAD_RUNNING:
            sched_policy_make_running(&policy, &t->entity);
            break;
        default:
            sched_policy_remove(&policy, &t->entity);
            break;
        }
    }
    if (t->process == 0)
        return;

    switch (state) {
    case THREAD_READY:
        pstate = PROCESS_READY;
        break;
    case THREAD_RUNNING:
        pstate = PROCESS_RUNNING;
        break;
    case THREAD_BLOCKED:
        pstate = PROCESS_BLOCKED;
        break;
    case THREAD_ZOMBIE:
        pstate = PROCESS_ZOMBIE;
        break;
    case THREAD_STOPPED:
        pstate = PROCESS_STOPPED;
        break;
    default:
        return;
    }

    if (t->process->desc.state != pstate)
        (void)process_set_state(t->process, pstate);
}

static struct trap_frame *sched_switch(struct trap_frame *frame)
{
    struct thread *prev = current_thread;
    struct thread *next;

    if (prev != 0 && prev->state == THREAD_RUNNING)
        set_thread_state(prev, THREAD_READY);

    next = pick_next();
    if (next == prev) {
        if (prev != 0)
            set_thread_state(prev, THREAD_RUNNING);
        return frame;
    }

    if (prev != 0)
        prev->sp = (u32 *)frame;

    if (next->process != 0) {
        (void)process_set_current(next->process);
        vm_space_activate(&next->process->vm);
    } else {
        (void)process_set_current(0);
        vm_space_activate(0);
    }

    set_thread_state(next, THREAD_RUNNING);
    current_thread = next;
    return (struct trap_frame *)next->sp;
}

void sched_init(void)
{
    u32 i;

    for (i = 0; i < FORTUNA_MAX_THREADS; i++) {
        threads[i].sp = 0;
        threads[i].wake_tick = 0;
        threads[i].process = 0;
        threads[i].id = (u8)i;
        threads[i].priority = 0;
        threads[i].state = THREAD_UNUSED;
        threads[i].reserved = 0;
        entity_thread[i] = &threads[i];
        entity_ptr[i] = &threads[i].entity;
    }

    sched_policy_init(&policy, entity_ptr, FORTUNA_MAX_THREADS);

    boot_thread.sp = 0;
    boot_thread.wake_tick = 0;
    boot_thread.process = 0;
    boot_thread.id = 0;
    boot_thread.priority = 0;
    boot_thread.state = THREAD_RUNNING;
    current_thread = &boot_thread;
    ticks = 0;
    need_resched = 0;

    idle_thread = thread_create(idle_main, 0, 0);
    if (idle_thread != 0) {
        sched_policy_set_idle(&idle_thread->entity, 1);
        sched_policy_remove(&policy, &idle_thread->entity);
        sched_policy_make_ready(&policy, &idle_thread->entity);
    }
}

struct thread *thread_create(void (*fn)(void *), void *arg, u8 priority)
{
    struct thread *t = thread_slot();
    struct trap_frame *frame;
    u32 *stack_top;

    if (t == 0 || priority > 31)
        return 0;

    stack_top = (u32 *)(stacks[t->id] + FORTUNA_STACK_SIZE);
    frame = (struct trap_frame *)((u8 *)stack_top - sizeof(struct trap_frame));
    memzero(frame, sizeof(struct trap_frame));

    frame->regs[9] = (u32)fn;
    frame->regs[10] = (u32)arg;
    frame->regs[1] = (u32)stack_top;
    frame->sepc = (u32)thread_trampoline;
    frame->sstatus = SSTATUS_SPP | SSTATUS_SPIE | SSTATUS_SUM;
    frame->pad[1] = (u32)stack_top;

    t->sp = (u32 *)frame;
    t->wake_tick = 0;
    t->process = 0;
    t->priority = priority;
    t->entity.priority = priority;
    sched_policy_set_idle(&t->entity, 0);
    sched_policy_set_rt(&t->entity, priority >= FORTUNA_RT_PRIORITY);
    sched_policy_new(&policy, &t->entity);
    set_thread_state(t, THREAD_READY);
    return t;
}

struct thread *thread_create_user(u32 entry, u32 user_sp, u8 priority,
                                 struct process *process)
{
    struct thread *t = thread_slot();
    struct trap_frame *frame;
    u32 *kstack_top;

    if (t == 0 || priority > 31 || process == 0 || !process->vm.used)
        return 0;
    if (user_sp <= VM_USER_STACK_BASE || user_sp > VM_USER_TOP)
        return 0;

    kstack_top = (u32 *)(stacks[t->id] + FORTUNA_STACK_SIZE);
    frame = (struct trap_frame *)((u8 *)kstack_top - sizeof(*frame));
    memzero(frame, sizeof(*frame));
    frame->regs[1] = user_sp;
    frame->sepc = entry;
    frame->sstatus = SSTATUS_SPIE | SSTATUS_SUM;
    frame->pad[1] = (u32)kstack_top;

    if (process_bind_thread(process, t) != 0)
        return 0;

    t->sp = (u32 *)frame;
    t->wake_tick = 0;
    t->process = process;
    t->priority = priority;
    t->entity.priority = priority;
    sched_policy_set_idle(&t->entity, 0);
    sched_policy_set_rt(&t->entity, priority >= FORTUNA_RT_PRIORITY);
    sched_policy_new(&policy, &t->entity);
    set_thread_state(t, THREAD_READY);
    return t;
}

struct thread *thread_fork_user(struct trap_frame *parent,
                                struct process *process, u8 priority)
{
    struct thread *t = thread_slot();
    struct trap_frame *frame;
    u32 *kstack_top;
    u32 user_sp;

    if (t == 0 || parent == 0 || process == 0 || !process->vm.used ||
        priority > 31)
        return 0;

    user_sp = parent->regs[1];
    if (user_sp <= VM_USER_STACK_BASE || user_sp > VM_USER_TOP)
        return 0;

    kstack_top = (u32 *)(stacks[t->id] + FORTUNA_STACK_SIZE);
    frame = (struct trap_frame *)((u8 *)kstack_top - sizeof(*frame));
    memcopy(frame, parent, sizeof(*frame));
    frame->regs[9] = 0; /* fork 在子进程返回 0 */
    frame->pad[1] = (u32)kstack_top;

    if (process_bind_thread(process, t) != 0)
        return 0;

    t->sp = (u32 *)frame;
    t->wake_tick = 0;
    t->process = process;
    t->priority = priority;
    t->entity.priority = priority;
    sched_policy_set_idle(&t->entity, 0);
    sched_policy_set_rt(&t->entity, priority >= FORTUNA_RT_PRIORITY);
    sched_policy_new(&policy, &t->entity);
    set_thread_state(t, THREAD_READY);
    return t;
}

void sched_exit_current(void)
{
    set_thread_state(current_thread, THREAD_ZOMBIE);
    need_resched = 1;
}

/*
 * 改线程优先级。用户态只允许 0..FORTUNA_RT_PRIORITY-1，把普通进程提进
 * RT 类会直接抢控制环的时间，不给这个口子。
 * 就绪线程立刻按新权重重新入队；运行中的线程等下一次切出时自然落到新
 * 位置，fair 权重在记账时读取，改完下一个 tick 就生效；阻塞的线程醒来
 * 入队时也用新优先级。
 */
int sched_set_priority(struct process *p, u8 priority)
{
    struct thread *t;

    if (p == 0 || priority >= FORTUNA_RT_PRIORITY)
        return -1;
    t = p->thread;
    if (t == 0 || t->process != p)
        return -1;
    t->priority = priority;
    t->entity.priority = priority;
    sched_policy_set_rt(&t->entity, 0);
    if (t->state == THREAD_READY)
        set_thread_state(t, THREAD_READY);
    return 0;
}

int sched_get_priority(struct process *p, u8 *out)
{
    if (p == 0 || out == 0)
        return -1;
    if (p->thread == 0 || p->thread->process != p)
        return -1;
    *out = p->thread->priority;
    return 0;
}

int sched_wake_process(struct process *p)
{
    struct thread *t;

    if (p == 0 || p->thread == 0)
        return -1;
    t = p->thread;
    if (t->process != p)
        return -1;
    if (t->state != THREAD_BLOCKED)
        return 0;
    p->wait_kind = SCHED_WAIT_NONE;
    p->wait_obj = 0;
    set_thread_state(t, THREAD_READY);
    sched_request();
    return 1;
}

/*
 * 事件等待：把当前线程挂到 (kind, obj) 上，最长睡 max_ticks 拍。
 * 调用点必须自己保证“检查条件”和“进入这里”之间没有别的线程能改状态，
 * 单核上 trap 入口关中断已满足；兜底只是防腐，不是设计意图。
 */
int sched_block_on(struct process *p, u32 kind, const void *obj,
                   u32 max_ticks)
{
    struct thread *t;

    if (p == 0 || kind == SCHED_WAIT_NONE)
        return -1;
    if (max_ticks == 0)
        max_ticks = SCHED_WAIT_TIMEOUT;
    t = p->thread;
    if (t == 0 || t != current_thread || t->state != THREAD_RUNNING)
        return -1;

    p->wait_kind = kind;
    p->wait_obj = obj;
    t->wake_tick = ticks + max_ticks;
    set_thread_state(t, THREAD_BLOCKED);
    sched_request();
    wait_running();
    p->wait_kind = SCHED_WAIT_NONE;
    p->wait_obj = 0;
    return 0;
}

u32 sched_wake_waiters(u32 kind, const void *obj)
{
    u32 i;
    u32 n = 0;

    if (kind == SCHED_WAIT_NONE)
        return 0;
    for (i = 0; i < FORTUNA_MAX_THREADS; i++) {
        struct thread *t = &threads[i];
        struct process *p = t->process;

        if (t->state != THREAD_BLOCKED || p == 0)
            continue;
        if (p->wait_kind != kind || p->wait_obj != obj)
            continue;
        p->wait_kind = SCHED_WAIT_NONE;
        p->wait_obj = 0;
        set_thread_state(t, THREAD_READY);
        n++;
    }
    if (n != 0) {
        wake_event_count += n;
        sched_request();
    }
    return n;
}

void sched_wake_stats(u32 *event, u32 *timeout)
{
    if (event != 0)
        *event = wake_event_count;
    if (timeout != 0)
        *timeout = wake_timeout_count;
}

/*
 * F003.14：SIGSTOP 把目标线程从 READY/RUNNING/BLOCKED 冻结到 STOPPED。
 * SIGCONT 只恢复 THREAD_STOPPED；恢复后按 READY 重新竞争，原来的
 * 阻塞点由内核栈里的系统调用循环自行重新判断。
 */
int sched_stop_process(struct process *p)
{
    struct thread *t;

    if (p == 0 || p->thread == 0)
        return -1;
    t = p->thread;
    if (t->process != p || t->state == THREAD_ZOMBIE)
        return -1;
    if (t->state == THREAD_STOPPED)
        return 0;
    p->desc.stop_sig = (u8)p->sig.last;
    p->desc.continued = 0;
    set_thread_state(t, THREAD_STOPPED);
    sched_request();
    return 1;
}

int sched_continue_process(struct process *p)
{
    struct thread *t;

    if (p == 0 || p->thread == 0)
        return -1;
    t = p->thread;
    if (t->process != p || t->state != THREAD_STOPPED)
        return 0;
    p->desc.stop_sig = 0;
    p->desc.continued = 1;
    set_thread_state(t, THREAD_READY);
    sched_request();
    return 1;
}

int sched_release_thread(struct thread *t)
{
    u32 i;

    if (t == 0 || t == current_thread)
        return -1;
    for (i = 0; i < FORTUNA_MAX_THREADS; i++) {
        if (&threads[i] == t)
            break;
    }
    if (i == FORTUNA_MAX_THREADS || t->state != THREAD_ZOMBIE)
        return -1;

    t->sp = 0;
    t->wake_tick = 0;
    t->process = 0;
    t->priority = 0;
    t->entity.priority = 0;
    set_thread_state(t, THREAD_UNUSED);
    return 0;
}

u32 sched_ticks(void)
{
    return ticks;
}

u32 sched_thread_capacity(void)
{
    return FORTUNA_MAX_THREADS;
}

int sched_thread_info(u32 index, u8 *priority, u8 *state)
{
    if (index >= FORTUNA_MAX_THREADS)
        return 0;
    if (threads[index].state == THREAD_UNUSED)
        return 0;
    if (priority != 0)
        *priority = threads[index].priority;
    if (state != 0)
        *state = threads[index].state;
    return 1;
}

u32 sched_thread_pid(u32 index)
{
    if (index >= FORTUNA_MAX_THREADS ||
        threads[index].state == THREAD_UNUSED ||
        threads[index].process == 0)
        return FORTUNA_PID_NONE;
    return threads[index].process->desc.pid;
}

u8 sched_thread_proc_state(u32 index)
{
    if (index >= FORTUNA_MAX_THREADS ||
        threads[index].state == THREAD_UNUSED ||
        threads[index].process == 0)
        return PROCESS_UNUSED;
    return threads[index].process->desc.state;
}

u32 sched_thread_proc_blocks(u32 index)
{
    if (index >= FORTUNA_MAX_THREADS ||
        threads[index].state == THREAD_UNUSED ||
        threads[index].process == 0)
        return 0;
    return threads[index].process->blocks;
}

u32 sched_current_index(void)
{
    u32 i;

    for (i = 0; i < FORTUNA_MAX_THREADS; i++) {
        if (&threads[i] == current_thread)
            return i;
    }
    return FORTUNA_MAX_THREADS;
}

const char *sched_state_name(u8 state)
{
    switch (state) {
    case THREAD_READY:
        return "READY";
    case THREAD_RUNNING:
        return "RUNNING";
    case THREAD_BLOCKED:
        return "BLOCKED";
    case THREAD_ZOMBIE:
        return "ZOMBIE";
    case THREAD_STOPPED:
        return "STOPPED";
    default:
        return "UNUSED";
    }
}

void sched_tick(void)
{
    u32 i;

    if (is_table_thread(current_thread)) {
        sched_policy_account(&policy, &current_thread->entity);
        /* 这一拍确实跑在 current 上，记进它的进程账本。 */
        if (current_thread->process != 0)
            current_thread->process->utime++;
    }
    ticks++;
    for (i = 0; i < FORTUNA_MAX_THREADS; i++) {
        struct thread *t = &threads[i];

        if (t->state == THREAD_BLOCKED &&
            (s32)(t->wake_tick - ticks) <= 0) {
            if (t->process != 0 &&
                t->process->wait_kind != SCHED_WAIT_NONE) {
                t->process->wait_kind = SCHED_WAIT_NONE;
                t->process->wait_obj = 0;
                wake_timeout_count++;
            }
            set_thread_state(t, THREAD_READY);
        }
    }
    need_resched = 1;
}

void sched_request(void)
{
    need_resched = 1;
    __asm__ volatile("csrs sip, %0" : : "r"(SIP_SSIP) : "memory");
}

void sched_mark_resched(void)
{
    need_resched = 1;
}

struct trap_frame *sched_on_trap(struct trap_frame *frame)
{
    if (!need_resched)
        return frame;
    need_resched = 0;
    return sched_switch(frame);
}

void thread_yield(void)
{
    if (current_thread->state == THREAD_RUNNING)
        set_thread_state(current_thread, THREAD_READY);
    sched_request();
    wait_running();
}

void thread_sleep(u32 sleep_ticks)
{
    if (sleep_ticks == 0) {
        thread_yield();
        return;
    }

#ifdef FORTUNA_RENODE
    /*
     * Renode 的 RiscV32 没有可用的 S-mode timer 中断，休眠线程无人唤醒。
     * 直接返回，让 shell 轮询继续推进。
     */
    if (!timer_irq_present())
        return;
#endif

    current_thread->wake_tick = ticks + sleep_ticks;
    set_thread_state(current_thread, THREAD_BLOCKED);
    sched_request();
    wait_running();
}

void thread_exit(void)
{
    set_thread_state(current_thread, THREAD_ZOMBIE);
    sched_request();
    for (;;)
        wait_interrupt();
}
