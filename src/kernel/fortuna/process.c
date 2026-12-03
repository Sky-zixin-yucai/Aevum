#include "process.h"

/*
 * F001：进程描述符的静态存放。
 *
 * 身份、父子/进程组/会话、信号位图与状态机全部由 common/proc 提供；
 * 本文件只保留 App 的载荷（Sv32 地址空间、fd 表、备用信号栈、重启现场）
 * 和内核策略守卫。任何在这里重新实现共享层循环的代码都属于重复，必须删。
 */
static struct process process_table[FORTUNA_MAX_PROCESSES];
static struct proc_table table;
static struct process *current_process;

_Static_assert(__builtin_offsetof(struct process, desc) == 0,
               "proc_desc must be the first member of struct process");

static int process_valid(const struct process *p)
{
    return p != 0 &&
           p->desc.slot < FORTUNA_MAX_PROCESSES &&
           &process_table[p->desc.slot] == p;
}

/* 清零 desc 之后的所有载荷，并重建 fd/vm 的空状态。 */
static void process_payload_reset(struct process *p)
{
    u32 offset = (u32)__builtin_offsetof(struct process, sig);

    proc_mem_zero((u8 *)p + offset, (u32)sizeof(struct process) - offset);
    fd_table_init(&p->fds);
    vm_space_reset(&p->vm);
}

/* exec 语义：handler/flags/备用栈/重启现场全部回到默认。 */
static void app_signal_state_reset(struct process *p)
{
    proc_sig_reset_handlers(&p->sig);
    p->restart_valid = 0;
    p->restart_pc = 0;
    p->restart_a0 = 0;
    p->sig_alt_base = 0;
    p->sig_alt_size = 0;
    p->sig_alt_valid = 0;
    p->sig_alt_active = 0;
}

void process_system_init(void)
{
    u32 i;

    for (i = 0; i < FORTUNA_MAX_PROCESSES; i++) {
        fd_table_close_all(&process_table[i].fds);
        proc_mem_zero(&process_table[i], (u32)sizeof(struct process));
        fd_table_init(&process_table[i].fds);
        vm_space_reset(&process_table[i].vm);
    }
    proc_table_init(&table, &process_table[0].desc, FORTUNA_MAX_PROCESSES,
                    (u32)sizeof(struct process));
    current_process = 0;
}

struct process *process_alloc(void)
{
    struct proc_desc *d = proc_table_alloc(&table);
    struct process *p;

    if (d == 0)
        return 0;
    p = (struct process *)d;
    process_payload_reset(p);
    return p;
}

int process_release(struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return -1;
    if (p == current_process || p->thread != 0)
        return -1;

    fd_table_close_all(&p->fds);
    process_payload_reset(p);
    return proc_table_release(&table, &p->desc);
}

int process_bind_thread(struct process *p, struct thread *t)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return -1;
    if (t == 0) {
        if (p->thread == 0)
            return -1;
        p->thread = 0;
        return 0;
    }
    if (p->desc.state == PROCESS_NEW || p->desc.state == PROCESS_ZOMBIE)
        return -1;
    if (p->thread != 0 && p->thread != t)
        return -1;

    p->thread = t;
    return 0;
}

int process_set_parent(struct process *child, struct process *parent)
{
    if (!process_valid(child) || child->desc.state != PROCESS_NEW ||
        !process_valid(parent) || parent->desc.state == PROCESS_UNUSED ||
        parent->desc.state == PROCESS_ZOMBIE)
        return -1;
    child->desc.parent = &parent->desc;
    child->desc.ppid = parent->desc.pid;
    return 0;
}

int process_set_exit_code(struct process *p, u32 code)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return -1;
    p->desc.exit_code = code;
    return 0;
}

int process_signal_can_send(const struct process *sender,
                            const struct process *target)
{
    if (!process_valid(sender) || !process_valid(target))
        return 0;
    if (sender->desc.state == PROCESS_UNUSED ||
        target->desc.state == PROCESS_UNUSED)
        return 0;
    if (target->desc.state == PROCESS_ZOMBIE)
        return 0;
    return sender == target || target->desc.parent == &sender->desc;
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
    if (sender->desc.state == PROCESS_UNUSED ||
        target->desc.state == PROCESS_UNUSED)
        return 0;
    if (target->desc.state == PROCESS_ZOMBIE)
        return 0;
    return sender->desc.sid == target->desc.sid && target->desc.pgid != 0;
}

u32 process_getpgid(const struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return 0;
    return p->desc.pgid;
}

u32 process_getsid(const struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return 0;
    return p->desc.sid;
}

/*
 * F003.15：只允许自己或直接子进程加入组。目标不能是会话组长；
 * 组必须已存在且与目标同会话，或 pgid 等于目标 pid（新建组）。
 */
int process_setpgid(struct process *p, u32 pgid)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED ||
        p->desc.state == PROCESS_ZOMBIE || pgid == 0)
        return -1;
    if (p->desc.pid == p->desc.sid)
        return -1;
    if (pgid == p->desc.pid) {
        p->desc.pgid = pgid;
        return 0;
    }

    /*
     * 组 leader 可能已经退出，但组里还有成员；只要还有同会话的活成员，
     * 该组就存在且可加入。跨会话的组一律拒绝。
     */
    if (!proc_table_group_exists(&table, pgid))
        return -1;
    if (!proc_table_group_in_session(&table, pgid, p->desc.sid))
        return -1;
    p->desc.pgid = pgid;
    return 0;
}

int process_setsid(struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED ||
        p->desc.state == PROCESS_ZOMBIE)
        return -1;
    if (p->desc.pid == p->desc.pgid)
        return -1;
    p->desc.sid = p->desc.pid;
    p->desc.pgid = p->desc.pid;
    return 0;
}

int process_group_exists(u32 pgid)
{
    return proc_table_group_exists(&table, pgid);
}

int process_group_in_session(u32 pgid, u32 sid)
{
    return proc_table_group_in_session(&table, pgid, sid);
}

int process_session_exists(u32 sid)
{
    return proc_table_session_exists(&table, sid);
}

/*
 * 以下 process_signal_* 只是 App 的状态守卫：ZOMBIE 不再收信号，UNUSED
 * 无意义。真正的位图操作只有 common/proc 一份。
 */
int process_signal_send(struct process *p, u32 sig)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED ||
        p->desc.state == PROCESS_ZOMBIE)
        return -1;
    return proc_sig_send(&p->sig, sig);
}

u32 process_signal_next(struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return 0;
    return proc_sig_next(&p->sig);
}

u32 process_signal_take(struct process *p, u32 set)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED ||
        p->desc.state == PROCESS_ZOMBIE)
        return 0;
    return proc_sig_take(&p->sig, set);
}

u32 process_signal_pending(const struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return 0;
    return proc_sig_pending(&p->sig);
}

u32 process_signal_last(const struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return 0;
    return proc_sig_last(&p->sig);
}

int process_signal_clear(struct process *p, u32 sig)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return -1;
    return proc_sig_clear(&p->sig, sig);
}

u32 process_signal_peek(const struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return 0;
    return proc_sig_peek(&p->sig);
}

u32 process_signal_peek_unblocked(const struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return 0;
    return proc_sig_peek_unblocked(&p->sig);
}

u32 process_signal_mask(const struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return 0;
    return proc_sig_mask(&p->sig);
}

int process_signal_mask_set(struct process *p, u32 how, u32 mask)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED ||
        p->desc.state == PROCESS_ZOMBIE)
        return -1;
    return proc_sig_mask_set(&p->sig, how, mask);
}

int process_sigaction(struct process *p, u32 sig, u32 handler)
{
    return process_sigaction_flags(p, sig, handler, 0);
}

int process_sigaction_flags(struct process *p, u32 sig, u32 handler, u32 flags)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED ||
        p->desc.state == PROCESS_ZOMBIE)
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
    return proc_sig_set_handler(&p->sig, sig, handler, flags);
}

u32 process_signal_handler(const struct process *p, u32 sig)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return FORTUNA_SIG_DFL;
    return proc_sig_handler(&p->sig, sig);
}

u32 process_signal_flags(const struct process *p, u32 sig)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return 0;
    return proc_sig_flags(&p->sig, sig);
}

/*
 * F003.13：备用信号栈必须落在当前唯一可写的用户栈页内，且不与
 * 正在执行 handler 的备用栈重叠。base/size 都是 16 B 对齐，
 * 最少 FORTUNA_SIG_ALT_MIN；disabled 状态用 base=size=0 表示。
 */
int process_signal_altstack_set(struct process *p, u32 base, u32 size)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED ||
        p->desc.state == PROCESS_ZOMBIE)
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
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED ||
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
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return 0;
    return p->sig_alt_active != 0;
}

u32 process_signal_interrupt_pending(const struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED ||
        p->desc.state == PROCESS_ZOMBIE)
        return 0;
    return proc_sig_interrupt_pending(&p->sig);
}

void process_syscall_restart_record(struct process *p, u32 pc, u32 a0)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED ||
        p->desc.state == PROCESS_ZOMBIE)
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
    if (!process_valid(child) || child->desc.state == PROCESS_UNUSED ||
        !process_valid(parent) || parent->desc.state == PROCESS_UNUSED)
        return -1;
    proc_sig_inherit(&child->sig, &parent->sig);
    child->sig_alt_base = parent->sig_alt_base;
    child->sig_alt_size = parent->sig_alt_size;
    child->sig_alt_valid = parent->sig_alt_valid;
    child->sig_alt_active = 0;
    child->restart_valid = 0;
    return 0;
}

int process_signal_reset(struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return -1;
    app_signal_state_reset(p);
    return 0;
}

int process_signal_enter(struct process *p, u32 sig)
{
    return process_signal_enter_alt(p, sig, 0);
}

int process_signal_enter_alt(struct process *p, u32 sig, int on_alt)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED ||
        (on_alt != 0 && p->sig_alt_valid == 0))
        return -1;
    if (proc_sig_enter(&p->sig, sig) != 0)
        return -1;
    p->sig_alt_active = on_alt != 0;
    return 0;
}

int process_signal_leave(struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return -1;
    if (proc_sig_leave(&p->sig) != 0)
        return -1;
    p->sig_alt_active = 0;
    return 0;
}

int process_signal_in_handler(const struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return 0;
    return proc_sig_in_handler(&p->sig);
}

int process_reparent_children(struct process *parent, struct process *new_parent)
{
    if (!process_valid(parent) || parent->desc.state == PROCESS_UNUSED)
        return -1;
    if (new_parent == parent)
        return -1;
    if (new_parent != 0 &&
        (!process_valid(new_parent) ||
         new_parent->desc.state == PROCESS_UNUSED))
        return -1;

    return proc_table_reparent(&table, &parent->desc,
                               new_parent != 0 ? &new_parent->desc : 0);
}

int process_reparent_orphans(struct process *parent)
{
    struct process *init;

    if (!process_valid(parent) || parent->desc.state == PROCESS_UNUSED)
        return -1;

    init = process_find(FORTUNA_INIT_PID);
    if (init == 0 || init == parent || init->desc.state == PROCESS_UNUSED ||
        init->desc.state == PROCESS_ZOMBIE)
        init = 0;
    return process_reparent_children(parent, init);
}

u32 process_parent_pid(const struct process *p)
{
    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return FORTUNA_PID_NONE;
    if (p->desc.parent == 0 || p->desc.parent->state == PROCESS_UNUSED)
        return FORTUNA_PID_NONE;
    return p->desc.parent->pid;
}

struct process *process_find(u32 pid)
{
    struct proc_desc *d = proc_table_find(&table, pid);

    return d != 0 ? (struct process *)d : 0;
}

struct process *process_at(u32 index)
{
    struct proc_desc *d = proc_table_at(&table, index);

    return d != 0 ? (struct process *)d : 0;
}

u32 process_capacity(void)
{
    return proc_table_capacity(&table);
}

u32 process_count(void)
{
    return proc_table_count(&table);
}

struct process *process_wait_scan(struct process *parent, u32 pid, u32 options,
                                  struct process **first)
{
    struct proc_desc *first_desc = 0;
    struct proc_desc *d;

    if (first != 0)
        *first = 0;
    if (parent == 0)
        return 0;
    d = proc_table_wait_scan(&table, parent->desc.pid, pid, options, &first_desc);
    if (first != 0 && first_desc != 0)
        *first = (struct process *)first_desc;
    return d != 0 ? (struct process *)d : 0;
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
    if (p->desc.state == PROCESS_UNUSED ||
        p->desc.state == PROCESS_NEW ||
        p->desc.state == PROCESS_ZOMBIE)
        return -1;

    current_process = p;
    return 0;
}

int process_set_state(struct process *p, enum process_state state)
{
    u8 from;

    if (!process_valid(p) || p->desc.state == PROCESS_UNUSED)
        return -1;

    from = p->desc.state;
    if (from == (u8)state)
        return 0;
    if (!proc_state_transition_allowed(from, (u8)state))
        return -1;

    if (state == PROCESS_BLOCKED)
        p->blocks++;
    p->desc.state = (u8)state;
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
    return proc_state_name((u8)state);
}
