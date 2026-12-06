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
/* 时间片验收用的三个计数：真切换、fair 换人、片耗尽。 */
static u32 switch_count;
static u32 fair_change_count;
static u32 slice_expire_count;
static u8 last_fair_id = SCHED_POLICY_NONE;
/* 片没耗尽就被切走的 fair 线程，下次上 CPU 优先接它。 */
static struct thread *preferred_fair;
/* 本拍新醒的 fair 位图：同一拍醒了不止一个时，按 vruntime 挑最欠账的。 */
static u32 wake_mask;
static u32 tick_wake_count;
static u32 wake_preempt_count;
/* 这一次 need_resched 是 RT 抢占引起的，切走时要把 prev 记成 preferred。 */
static int preempting;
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

static struct thread *pick_woken(void)
{
    struct thread *best = 0;
    u32 i;

    for (i = 0; i < FORTUNA_MAX_THREADS; i++) {
        struct thread *t;

        if ((wake_mask & (1u << i)) == 0)
            continue;
        t = &threads[i];
        if (t->state != THREAD_READY || t->entity.rt || t->entity.idle) {
            /* 已经又睡下或者被接走了，这一位作废。 */
            wake_mask &= ~(1u << i);
            continue;
        }
        if (best == 0 || t->entity.vruntime < best->entity.vruntime)
            best = t;
    }
    return best;
}

static struct thread *pick_next(void)
{
    sched_entity_t *head = sched_policy_peek(&policy);

    if (head == 0)
        return idle_thread;
    /*
     * RT 就绪时片不能挡路；fair 分两种：
     *   wake_mask —— 本拍有 fair 刚醒，先把它们中最欠账的那个放上来；
     *   否则 —— 把上一个“片还没用完”的线程接回来。
     * 没有这一段，RT 每拍打断一次，pick 就按 vruntime 换一次人，片长只剩
     * “累计四拍”的意思，换人次数跟片耗尽次数对不上。
     */
    if (!head->rt) {
        struct thread *w = pick_woken();

        if (w != 0) {
            sched_policy_remove(&policy, &w->entity);
            return w;
        }
        {
            struct thread *p = preferred_fair;

            if (p != 0 && p->state == THREAD_READY && p->slice_left > 0) {
                sched_policy_remove(&policy, &p->entity);
                return p;
            }
        }
    }
    {
        sched_entity_t *entity = sched_policy_pick(&policy);

        if (entity != 0)
            return entity_thread[entity->id];
    }
    return idle_thread;
}

static int is_table_thread(const struct thread *t)
{
    return t >= &threads[0] && t < &threads[FORTUNA_MAX_THREADS];
}

/*
 * 片内要不要让 RT 先跑。只看 RT 位图，不掺 fair。
 *
 * fair 的唤醒判定不能走这里：RT 每拍都醒，peek 永远先返回 RT，fair 那一支
 * 根本轮不到。所以 tick 里对“本拍刚醒的 fair”单独比 vruntime，见 sched_tick。
 */
static int sched_rt_preempts(void)
{
    sched_entity_t *next;
    sched_entity_t *cur;

    if (!is_table_thread(current_thread))
        return 0;
    cur = &current_thread->entity;
    next = sched_policy_peek(&policy);
    if (next == 0 || next == cur || next->idle || !next->rt)
        return 0;
    return cur->rt == 0 || next->priority > cur->priority;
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
    /*
     * 刚醒的那个拿到 CPU 后，只销它自己那一位：同一拍还醒着别人时留到下一次
     * pick，否则它们又要被 preferred 压到片耗尽。
     */
    if (next != 0 && is_table_thread(next) && !next->entity.rt &&
        !next->entity.idle)
        wake_mask &= ~(1u << next->id);
    if (next == prev) {
        if (prev != 0 && is_table_thread(prev) &&
            prev->slice_left == 0)
            prev->slice_left = SCHED_SLICE_TICKS;
        if (prev != 0)
            set_thread_state(prev, THREAD_RUNNING);
        return frame;
    }

    switch_count++;
    if (preempting) {
        /* RT 打断的 fair 线程留着剩余片，切回来先接着它跑。 */
        if (prev != 0 && is_table_thread(prev) &&
            prev->state == THREAD_READY && !prev->entity.rt &&
            !prev->entity.idle && prev->slice_left > 0)
            preferred_fair = prev;
        else
            preferred_fair = 0;
        preempting = 0;
    }
    /*
     * fair 之间的人换没换，不能只看 prev/next 两边都是 fair：这里的实际路径
     * 是 fair → RT → fair，prev 每次都是 RT。改成“fair 每次上 CPU 时和上一个
     * 上 CPU 的 fair 比”，才数得到真正的换人。
     */
    if (is_table_thread(next) && !next->entity.rt && !next->entity.idle &&
        last_fair_id != next->entity.id) {
        last_fair_id = next->entity.id;
        fair_change_count++;
    }
    /* 额度用完才续下一片；被抢占的线程留着剩余片，回来接着用。 */
    if (next->slice_left == 0)
        next->slice_left = SCHED_SLICE_TICKS;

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
        threads[i].slice_left = SCHED_SLICE_TICKS;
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
    boot_thread.slice_left = SCHED_SLICE_TICKS;
    current_thread = &boot_thread;
    ticks = 0;
    need_resched = 0;
    switch_count = 0;
    fair_change_count = 0;
    last_fair_id = SCHED_POLICY_NONE;
    preferred_fair = 0;
    wake_mask = 0;
    wake_mask = 0;
    preempting = 0;
    slice_expire_count = 0;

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
    t->slice_left = SCHED_SLICE_TICKS;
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
    t->slice_left = SCHED_SLICE_TICKS;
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
    t->slice_left = SCHED_SLICE_TICKS;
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
        /* 事件唤醒要抢，不能让上一片的旧主把它挡在后面。 */
        preferred_fair = 0;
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
    int woke = 0;
    sched_entity_t *woken_fair = 0;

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
            woke = 1;
            tick_wake_count++;
            /*
             * 只记本拍真醒来的 fair，而且取最欠账的那个。不能用 peek 顶上
             * 那个：堆顶可能是早就该跑、只是被片挡住的线程，拿它比等于
             * 每拍都抢。
             */
            if (!t->entity.rt && !t->entity.idle &&
                (woken_fair == 0 ||
                 t->entity.vruntime < woken_fair->vruntime))
                woken_fair = &t->entity;
            if (!t->entity.rt && !t->entity.idle)
                wake_mask |= 1u << i;
        }
    }

    /*
     * 片内不重选，只认三件事：片耗尽、有更高优先级的 RT 醒来、本拍醒来的
     * fair 比当前更欠账。事件唤醒走 sched_request()，不经过这里。
     */
    if (!is_table_thread(current_thread)) {
        need_resched = 1;
    } else if (current_thread->state == THREAD_RUNNING) {
        if (!current_thread->entity.rt) {
            if (current_thread->slice_left > 0)
                current_thread->slice_left--;
            if (current_thread->slice_left == 0) {
                slice_expire_count++;
                /* 片用完就该换人，不接旧主。 */
                preferred_fair = 0;
                need_resched = 1;
            }
        }
        if (!need_resched && woke && sched_rt_preempts()) {
            /* RT 抢：让位，但被抢的 fair 保留剩余片，回来接着用完。 */
            wake_preempt_count++;
            preempting = 1;
            need_resched = 1;
        }
        /*
         * fair 的唤醒判定单独做，不和上面互斥：RT 常常和 fair 同一拍醒，
         * 若因为 RT 先置了 need_resched 就把这条跳过去，wake_mask 不会置位，
         * RT 让出 CPU 后 preferred 又把旧主接回来，I/O 型就等满整片。
         * 位也不在这一拍销，留到 pick 真把它选上来为止。
         */
        if (woken_fair != 0) {
            /*
             * 有 fair 醒来就让旧主靠边，不比 vruntime：一直醒着、只是被片挡住的
             * 线程和刚醒的算出来可能一样，严格比会漏掉；纯 CPU 之间的竞争不走
             * 这条，片长照旧。
             */
            if (!need_resched) {
                wake_preempt_count++;
                need_resched = 1;
            }
        }
    }
}

void sched_stats(u32 *switches, u32 *fair_switches, u32 *slices,
                 u32 *wake_preempts, u32 *tick_wakes)
{
    if (switches != 0)
        *switches = switch_count;
    if (fair_switches != 0)
        *fair_switches = fair_change_count;
    if (wake_preempts != 0)
        *wake_preempts = wake_preempt_count;
    if (tick_wakes != 0)
        *tick_wakes = tick_wake_count;
    if (slices != 0)
        *slices = slice_expire_count;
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
    /* 主动让出就是不接旧片，否则 yield 会变成空操作。 */
    preferred_fair = 0;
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
