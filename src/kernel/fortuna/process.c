#include "process.h"

/*
 * F001：进程描述符的静态存放。
 *
 * 这里不分配堆，不建 free list，不碰上下文。
 * 16 个槽位对 bring-up 足够，分配就是线性找第一个 UNUSED。
 * 等真正有调度器时再决定是否换成 free list 或 per-CPU 表。
 */
static struct process process_table[FORTUNA_MAX_PROCESSES];
static struct process *current_process;
static u32 next_pid = 1u;

static int process_valid(const struct process *p)
{
    return p != 0 &&
           p->slot < FORTUNA_MAX_PROCESSES &&
           &process_table[p->slot] == p;
}

static void signal_handlers_clear(struct process *p)
{
    u32 i;

    for (i = 0; i <= FORTUNA_SIG_MAX; i++) {
        p->sig_handler[i] = FORTUNA_SIG_DFL;
        p->sig_flags[i] = 0;
    }
    p->in_handler = 0;
    p->active_sig = 0;
    p->restart_valid = 0;
    p->restart_pc = 0;
    p->restart_a0 = 0;
    p->sig_alt_base = 0;
    p->sig_alt_size = 0;
    p->sig_alt_valid = 0;
    p->sig_alt_active = 0;
}

static void process_clear(struct process *p)
{
    fd_table_close_all(&p->fds);
    p->pid = FORTUNA_PID_NONE;
    p->pgid = 0;
    p->sid = 0;
    p->blocks = 0;
    p->exit_code = 0;
    p->pending = 0;
    p->last_sig = 0;
    p->sig_blocked = 0;
    signal_handlers_clear(p);
    p->parent = 0;
    p->thread = 0;
    fd_table_init(&p->fds);
    vm_space_reset(&p->vm);
    p->state = PROCESS_UNUSED;
    p->slot = 0;
    p->waiting_child = 0;
    p->stop_sig = 0;
    p->continued = 0;
}

static int process_transition_allowed(enum process_state from,
                                      enum process_state to)
{
    switch (from) {
    case PROCESS_NEW:
        return to == PROCESS_READY;
    case PROCESS_READY:
        return to == PROCESS_RUNNING || to == PROCESS_STOPPED ||
               to == PROCESS_ZOMBIE;
    case PROCESS_RUNNING:
        return to == PROCESS_READY ||
               to == PROCESS_BLOCKED ||
               to == PROCESS_STOPPED ||
               to == PROCESS_ZOMBIE;
    case PROCESS_BLOCKED:
        return to == PROCESS_READY || to == PROCESS_STOPPED ||
               to == PROCESS_ZOMBIE;
    case PROCESS_STOPPED:
        return to == PROCESS_READY || to == PROCESS_ZOMBIE;
    default:
        return 0;
    }
}

void process_system_init(void)
{
    u32 i;

    for (i = 0; i < FORTUNA_MAX_PROCESSES; i++) {
        process_clear(&process_table[i]);
        process_table[i].slot = (u8)i;
    }

    current_process = 0;
    next_pid = 1u;
}

struct process *process_alloc(void)
{
    u32 i;

    for (i = 0; i < FORTUNA_MAX_PROCESSES; i++) {
        struct process *p = &process_table[i];

        if (p->state != PROCESS_UNUSED)
            continue;

        p->pid = next_pid++;
        if (next_pid == FORTUNA_PID_NONE)
            next_pid = 1u;

        p->pgid = p->pid;
        p->sid = p->pid;
        p->blocks = 0;
        p->exit_code = 0;
        p->pending = 0;
        p->last_sig = 0;
        p->sig_blocked = 0;
        signal_handlers_clear(p);
        p->parent = 0;
        p->thread = 0;
        fd_table_init(&p->fds);
        vm_space_reset(&p->vm);
        p->state = PROCESS_NEW;
        p->slot = (u8)i;
        p->waiting_child = 0;
        p->stop_sig = 0;
        p->continued = 0;
        return p;
    }

    return 0;
}

int process_release(struct process *p)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED)
        return -1;
    if (p == current_process || p->thread != 0)
        return -1;

    process_clear(p);
    return 0;
}

int process_bind_thread(struct process *p, struct thread *t)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED)
        return -1;
    if (t == 0) {
        if (p->thread == 0)
            return -1;
        p->thread = 0;
        return 0;
    }
    if (p->state == PROCESS_NEW || p->state == PROCESS_ZOMBIE)
        return -1;
    if (p->thread != 0 && p->thread != t)
        return -1;

    p->thread = t;
    return 0;
}

int process_set_parent(struct process *child, struct process *parent)
{
    if (!process_valid(child) || child->state != PROCESS_NEW ||
        !process_valid(parent) || parent->state == PROCESS_UNUSED ||
        parent->state == PROCESS_ZOMBIE)
        return -1;
    child->parent = parent;
    return 0;
}

int process_set_exit_code(struct process *p, u32 code)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED)
        return -1;
    p->exit_code = code;
    return 0;
}

int process_signal_can_send(const struct process *sender,
                            const struct process *target)
{
    if (!process_valid(sender) || !process_valid(target))
        return 0;
    if (sender->state == PROCESS_UNUSED || target->state == PROCESS_UNUSED)
        return 0;
    if (target->state == PROCESS_ZOMBIE)
        return 0;
    return sender == target || target->parent == sender;
}

/*
 * F003.15：进程组信号的权限比单进程宽：同一会话内的进程可以给组内
 * 任意成员发信号，不要求父子关系。跨会话一律拒绝。
 */
int process_signal_can_send_group(const struct process *sender,
                                  const struct process *target)
{
    if (!process_valid(sender) || !process_valid(target))
        return 0;
    if (sender->state == PROCESS_UNUSED || target->state == PROCESS_UNUSED)
        return 0;
    if (target->state == PROCESS_ZOMBIE)
        return 0;
    return sender->sid == target->sid && target->pgid != 0;
}

u32 process_getpgid(const struct process *p)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED)
        return 0;
    return p->pgid;
}

u32 process_getsid(const struct process *p)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED)
        return 0;
    return p->sid;
}

/*
 * F003.15：只允许自己或直接子进程加入组。目标不能是会话组长；
 * 组必须已存在且与目标同会话，或 pgid 等于目标 pid（新建组）。
 */
int process_setpgid(struct process *p, u32 pgid)
{
    u32 i;
    int found = 0;

    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        p->state == PROCESS_ZOMBIE || pgid == 0)
        return -1;
    if (p->pid == p->sid)
        return -1;
    if (pgid == p->pid) {
        p->pgid = pgid;
        return 0;
    }

    /*
     * 组 leader 可能已经退出，但组里还有成员；不能只按 pgid==pid 找 leader。
     * 任一活成员存在且会话一致，就说明该组可加入。
     */
    for (i = 0; i < FORTUNA_MAX_PROCESSES; i++) {
        struct process *q = &process_table[i];

        if (q->state == PROCESS_UNUSED || q->state == PROCESS_ZOMBIE ||
            q->pgid != pgid)
            continue;
        if (q->sid != p->sid)
            return -1;
        found = 1;
        break;
    }
    if (!found)
        return -1;
    p->pgid = pgid;
    return 0;
}

int process_setsid(struct process *p)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        p->state == PROCESS_ZOMBIE)
        return -1;
    if (p->pid == p->pgid)
        return -1;
    p->sid = p->pid;
    p->pgid = p->pid;
    return 0;
}

int process_group_exists(u32 pgid)
{
    u32 i;

    if (pgid == 0)
        return 0;
    for (i = 0; i < FORTUNA_MAX_PROCESSES; i++) {
        struct process *p = &process_table[i];

        if (p->state != PROCESS_UNUSED && p->state != PROCESS_ZOMBIE &&
            p->pgid == pgid)
            return 1;
    }
    return 0;
}

int process_group_in_session(u32 pgid, u32 sid)
{
    u32 i;

    if (pgid == 0 || sid == 0)
        return 0;
    for (i = 0; i < FORTUNA_MAX_PROCESSES; i++) {
        struct process *p = &process_table[i];

        if (p->state != PROCESS_UNUSED && p->state != PROCESS_ZOMBIE &&
            p->pgid == pgid && p->sid == sid)
            return 1;
    }
    return 0;
}

int process_session_exists(u32 sid)
{
    u32 i;

    if (sid == 0)
        return 0;
    for (i = 0; i < FORTUNA_MAX_PROCESSES; i++) {
        struct process *p = &process_table[i];

        if (p->state != PROCESS_UNUSED && p->state != PROCESS_ZOMBIE &&
            p->sid == sid)
            return 1;
    }
    return 0;
}

int process_signal_send(struct process *p, u32 sig)
{
    u32 bit;

    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        p->state == PROCESS_ZOMBIE)
        return -1;
    if (sig == 0 || sig > FORTUNA_SIG_MAX)
        return -1;
    bit = 1u << (sig - 1u);
    if (process_signal_handler(p, sig) == FORTUNA_SIG_IGN) {
        p->pending &= ~bit;
        p->last_sig = sig;
        return 0;
    }
    p->pending |= bit;
    p->last_sig = sig;
    return 0;
}

u32 process_signal_next(struct process *p)
{
    u32 sig;

    if (!process_valid(p) || p->state == PROCESS_UNUSED || p->pending == 0)
        return 0;
    for (sig = 1; sig <= FORTUNA_SIG_MAX; sig++) {
        u32 bit = 1u << (sig - 1u);

        if ((p->pending & bit) == 0)
            continue;
        p->pending &= ~bit;
        p->last_sig = sig;
        return sig;
    }
    return 0;
}

/*
 * F003.10：只从 set 选中的 pending 里取最低信号号，其他 pending 保持不动。
 * 内核单核运行，检查与清除之间不会切到另一个进程，因此这是一次原子取走。
 */
u32 process_signal_take(struct process *p, u32 set)
{
    u32 sig;

    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        p->state == PROCESS_ZOMBIE || p->pending == 0 || set == 0)
        return 0;
    for (sig = 1; sig <= FORTUNA_SIG_MAX; sig++) {
        u32 bit = 1u << (sig - 1u);

        if ((p->pending & bit) == 0 || (set & bit) == 0)
            continue;
        p->pending &= ~bit;
        p->last_sig = sig;
        return sig;
    }
    return 0;
}

u32 process_signal_pending(const struct process *p)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED)
        return 0;
    return p->pending;
}

u32 process_signal_last(const struct process *p)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED)
        return 0;
    return p->last_sig;
}

int process_signal_clear(struct process *p, u32 sig)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        sig == 0 || sig > FORTUNA_SIG_MAX)
        return -1;
    p->pending &= ~(1u << (sig - 1u));
    return 0;
}

u32 process_signal_peek(const struct process *p)
{
    u32 sig;

    if (!process_valid(p) || p->state == PROCESS_UNUSED || p->pending == 0)
        return 0;
    for (sig = 1; sig <= FORTUNA_SIG_MAX; sig++) {
        if ((p->pending & (1u << (sig - 1u))) != 0)
            return sig;
    }
    return 0;
}

u32 process_signal_peek_unblocked(const struct process *p)
{
    u32 sig;

    if (!process_valid(p) || p->state == PROCESS_UNUSED || p->pending == 0)
        return 0;
    for (sig = 1; sig <= FORTUNA_SIG_MAX; sig++) {
        u32 bit = 1u << (sig - 1u);

        if ((p->pending & bit) == 0)
            continue;
        if (sig != FORTUNA_SIGKILL && (p->sig_blocked & bit) != 0)
            continue;
        return sig;
    }
    return 0;
}

u32 process_signal_mask(const struct process *p)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED)
        return 0;
    return p->sig_blocked;
}

int process_signal_mask_set(struct process *p, u32 how, u32 mask)
{
    u32 bits = mask & 0x7ffffffeu;
    u32 blocked;

    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        p->state == PROCESS_ZOMBIE || how > FORTUNA_SIG_SETMASK)
        return -1;
    bits &= ~(1u << (FORTUNA_SIGKILL - 1u));
    bits &= ~(1u << (FORTUNA_SIGSTOP - 1u));
    blocked = p->sig_blocked;
    if (how == FORTUNA_SIG_BLOCK)
        blocked |= bits;
    else if (how == FORTUNA_SIG_UNBLOCK)
        blocked &= ~bits;
    else
        blocked = bits;
    blocked &= ~(1u << (FORTUNA_SIGKILL - 1u));
    blocked &= ~(1u << (FORTUNA_SIGSTOP - 1u));
    p->sig_blocked = blocked;
    return 0;
}

int process_sigaction(struct process *p, u32 sig, u32 handler)
{
    return process_sigaction_flags(p, sig, handler, 0);
}

int process_sigaction_flags(struct process *p, u32 sig, u32 handler, u32 flags)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        p->state == PROCESS_ZOMBIE)
        return -1;
    if (sig == 0 || sig > FORTUNA_SIG_MAX ||
        sig == FORTUNA_SIGKILL || sig == FORTUNA_SIGSTOP)
        return -1;
    /*
     * 页错误必须先能投递出 SIGSEGV；忽略它会让故障指令反复重入。
     * 这里直接拒绝，避免用户态把缺页变成死循环。
     */
    if (sig == FORTUNA_SIGSEGV && handler == FORTUNA_SIG_IGN)
        return -1;
    if ((flags & ~(FORTUNA_SA_RESTART | FORTUNA_SA_ONSTACK)) != 0)
        return -1;
    if (handler != FORTUNA_SIG_DFL && handler != FORTUNA_SIG_IGN) {
        if (handler < VM_USER_CODE_BASE ||
            handler >= VM_USER_CODE_BASE + VM_USER_CODE_SIZE ||
            (handler & 1u) != 0)
            return -1;
    } else {
        flags = 0;
    }
    p->sig_handler[sig] = handler;
    p->sig_flags[sig] = flags;
    if (handler == FORTUNA_SIG_IGN)
        p->pending &= ~(1u << (sig - 1u));
    return 0;
}

u32 process_signal_handler(const struct process *p, u32 sig)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        sig == 0 || sig > FORTUNA_SIG_MAX)
        return FORTUNA_SIG_DFL;
    return p->sig_handler[sig];
}

u32 process_signal_flags(const struct process *p, u32 sig)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        sig == 0 || sig > FORTUNA_SIG_MAX)
        return 0;
    return p->sig_flags[sig];
}

/*
 * F003.13：备用信号栈必须落在当前唯一可写的用户栈页内，且不与
 * 正在执行 handler 的备用栈重叠。base/size 都是 16 B 对齐，
 * 最少 FORTUNA_SIG_ALT_MIN；disabled 状态用 base=size=0 表示。
 */
int process_signal_altstack_set(struct process *p, u32 base, u32 size)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        p->state == PROCESS_ZOMBIE)
        return -1;
    if (p->sig_alt_active != 0)
        return -1;
    if (base == 0 && size == 0) {
        p->sig_alt_base = 0;
        p->sig_alt_size = 0;
        p->sig_alt_valid = 0;
        return 0;
    }
    if (base == 0 || size == 0 || size < FORTUNA_SIG_ALT_MIN ||
        (base & 15u) != 0 || (size & 15u) != 0 ||
        base < VM_USER_STACK_BASE ||
        base + size < base || base + size > VM_USER_TOP)
        return -1;
    p->sig_alt_base = base;
    p->sig_alt_size = size;
    p->sig_alt_valid = 1;
    return 0;
}

int process_signal_altstack_get(const struct process *p, u32 *base, u32 *size)
{
    if (base != 0)
        *base = 0;
    if (size != 0)
        *size = 0;
    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        p->sig_alt_valid == 0)
        return 0;
    if (base != 0)
        *base = p->sig_alt_base;
    if (size != 0)
        *size = p->sig_alt_size;
    return 0;
}

int process_signal_altstack_active(const struct process *p)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED)
        return 0;
    return p->sig_alt_active != 0;
}

/*
 * F003.12：只返回“现在会打断阻塞系统调用”的信号。
 * SIGKILL 不进入延迟集合；handler 正在运行时，其他信号按 F003.5
 * 延迟，不能让 handler 自己的阻塞调用被第二次打断；SIG_IGN 和默认
 * 忽略的 SIGCHLD 也不算。
 */
u32 process_signal_interrupt_pending(const struct process *p)
{
    u32 pending;
    u32 sig;

    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        p->state == PROCESS_ZOMBIE)
        return 0;
    pending = p->pending;
    if ((pending & (1u << (FORTUNA_SIGKILL - 1u))) != 0)
        return FORTUNA_SIGKILL;
    if (p->in_handler != 0)
        return 0;
    for (sig = 1; sig <= FORTUNA_SIG_MAX; sig++) {
        u32 bit = 1u << (sig - 1u);
        u32 handler;

        if ((pending & bit) == 0 || (p->sig_blocked & bit) != 0)
            continue;
        handler = p->sig_handler[sig];
        if (sig == FORTUNA_SIGCHLD &&
            (handler == FORTUNA_SIG_DFL || handler == FORTUNA_SIG_IGN))
            continue;
        if (sig == FORTUNA_SIGCONT &&
            (handler == FORTUNA_SIG_DFL || handler == FORTUNA_SIG_IGN))
            continue;
        if (handler == FORTUNA_SIG_IGN)
            continue;
        return sig;
    }
    return 0;
}

void process_syscall_restart_record(struct process *p, u32 pc, u32 a0)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        p->state == PROCESS_ZOMBIE)
        return;
    p->restart_pc = pc;
    p->restart_a0 = a0;
    p->restart_valid = 1;
}

int process_syscall_restart_take(struct process *p, u32 *pc, u32 *a0)
{
    if (!process_valid(p) || p->restart_valid == 0)
        return 0;
    if (pc != 0)
        *pc = p->restart_pc;
    if (a0 != 0)
        *a0 = p->restart_a0;
    p->restart_valid = 0;
    return 1;
}

void process_syscall_restart_clear(struct process *p)
{
    if (!process_valid(p))
        return;
    p->restart_valid = 0;
    p->restart_pc = 0;
    p->restart_a0 = 0;
}

int process_signal_inherit(struct process *child,
                           const struct process *parent)
{
    u32 i;

    if (!process_valid(child) || child->state == PROCESS_UNUSED ||
        !process_valid(parent) || parent->state == PROCESS_UNUSED)
        return -1;
    for (i = 0; i <= FORTUNA_SIG_MAX; i++) {
        child->sig_handler[i] = parent->sig_handler[i];
        child->sig_flags[i] = parent->sig_flags[i];
    }
    child->sig_blocked = parent->sig_blocked;
    child->sig_alt_base = parent->sig_alt_base;
    child->sig_alt_size = parent->sig_alt_size;
    child->sig_alt_valid = parent->sig_alt_valid;
    child->sig_alt_active = 0;
    child->in_handler = 0;
    child->active_sig = 0;
    child->restart_valid = 0;
    return 0;
}

int process_signal_reset(struct process *p)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED)
        return -1;
    signal_handlers_clear(p);
    p->in_handler = 0;
    return 0;
}

int process_signal_enter(struct process *p, u32 sig)
{
    return process_signal_enter_alt(p, sig, 0);
}

int process_signal_enter_alt(struct process *p, u32 sig, int on_alt)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        p->in_handler != 0 || sig == 0 || sig > FORTUNA_SIG_MAX ||
        (on_alt != 0 && p->sig_alt_valid == 0))
        return -1;
    p->in_handler = 1;
    p->active_sig = (u8)sig;
    p->sig_alt_active = on_alt != 0;
    return 0;
}

int process_signal_leave(struct process *p)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED ||
        p->in_handler == 0)
        return -1;
    p->in_handler = 0;
    p->active_sig = 0;
    p->sig_alt_active = 0;
    return 0;
}

int process_signal_in_handler(const struct process *p)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED)
        return 0;
    return p->in_handler != 0;
}

int process_reparent_children(struct process *parent, struct process *new_parent)
{
    u32 i;
    int moved = 0;

    if (!process_valid(parent) || parent->state == PROCESS_UNUSED)
        return -1;
    if (new_parent == parent)
        return -1;
    if (new_parent != 0 &&
        (!process_valid(new_parent) || new_parent->state == PROCESS_UNUSED))
        return -1;

    for (i = 0; i < FORTUNA_MAX_PROCESSES; i++) {
        struct process *p = &process_table[i];

        if (p == parent || p->state == PROCESS_UNUSED || p->parent != parent)
            continue;
        p->parent = new_parent;
        moved++;
    }
    return moved;
}

int process_reparent_orphans(struct process *parent)
{
    struct process *init;

    if (!process_valid(parent) || parent->state == PROCESS_UNUSED)
        return -1;

    init = process_find(FORTUNA_INIT_PID);
    if (init == 0 || init == parent || init->state == PROCESS_UNUSED ||
        init->state == PROCESS_ZOMBIE)
        init = 0;
    return process_reparent_children(parent, init);
}

u32 process_parent_pid(const struct process *p)
{
    if (!process_valid(p) || p->state == PROCESS_UNUSED)
        return FORTUNA_PID_NONE;
    if (p->parent == 0 || p->parent->state == PROCESS_UNUSED)
        return FORTUNA_PID_NONE;
    return p->parent->pid;
}

struct process *process_find(u32 pid)
{
    u32 i;

    if (pid == FORTUNA_PID_NONE)
        return 0;

    for (i = 0; i < FORTUNA_MAX_PROCESSES; i++) {
        struct process *p = &process_table[i];

        if (p->state != PROCESS_UNUSED && p->pid == pid)
            return p;
    }

    return 0;
}

struct process *process_at(u32 index)
{
    if (index >= FORTUNA_MAX_PROCESSES)
        return 0;
    return &process_table[index];
}

u32 process_capacity(void)
{
    return FORTUNA_MAX_PROCESSES;
}

u32 process_count(void)
{
    u32 i;
    u32 count = 0;

    for (i = 0; i < FORTUNA_MAX_PROCESSES; i++) {
        if (process_table[i].state != PROCESS_UNUSED)
            count++;
    }

    return count;
}

struct process *process_current(void)
{
    return current_process;
}

int process_set_current(struct process *p)
{
    if (p == 0) {
        current_process = 0;
        return 0;
    }

    if (!process_valid(p))
        return -1;
    if (p->state == PROCESS_UNUSED ||
        p->state == PROCESS_NEW ||
        p->state == PROCESS_ZOMBIE)
        return -1;

    current_process = p;
    return 0;
}

int process_set_state(struct process *p, enum process_state state)
{
    enum process_state from;

    if (!process_valid(p) || p->state == PROCESS_UNUSED)
        return -1;

    from = (enum process_state)p->state;
    if (from == state)
        return 0;
    if (!process_transition_allowed(from, state))
        return -1;

    if (state == PROCESS_BLOCKED)
        p->blocks++;
    p->state = (u8)state;
    return 0;
}

int process_current_set_state(enum process_state state)
{
    if (current_process == 0)
        return -1;
    return process_set_state(current_process, state);
}

const char *process_state_name(enum process_state state)
{
    switch (state) {
    case PROCESS_UNUSED:
        return "unused";
    case PROCESS_NEW:
        return "new";
    case PROCESS_READY:
        return "ready";
    case PROCESS_RUNNING:
        return "running";
    case PROCESS_BLOCKED:
        return "blocked";
    case PROCESS_ZOMBIE:
        return "zombie";
    case PROCESS_STOPPED:
        return "stopped";
    default:
        return "unknown";
    }
}
