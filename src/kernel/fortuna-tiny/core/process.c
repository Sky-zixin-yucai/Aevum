#include "process.h"

#include "config.h"
#include "error.h"
#include "task.h"
#include "uart.h"

/*
 * 进程身份、父子/组会话、信号位图与进程表全部来自 common/proc。
 * 本文件只保留 Tiny 的载荷（静态栈、任务绑定、console fd、trap 帧）
 * 以及 M-mode 特有的 fork/exec/sigreturn 现场处理。
 */
static struct tiny_process g_procs[TINY_PROC_MAX];
static struct proc_table g_table;
static uint8_t g_proc_stacks[TINY_PROC_MAX][TINY_PROC_STACK_SIZE]
    __attribute__((aligned(16)));

static void mem_copy(void *dst, const void *src, size_t len)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    while (len-- != 0u)
        *d++ = *s++;
}

static void mem_clear(void *dst, size_t len)
{
    uint8_t *d = (uint8_t *)dst;

    while (len-- != 0u)
        *d++ = 0u;
}

/* freestanding 下结构体赋值仍可能落到 memcpy/memset，链接器没有 libc。 */
void *memcpy(void *dst, const void *src, size_t len)
{
    mem_copy(dst, src, len);
    return dst;
}

void *memset(void *dst, int value, size_t len)
{
    uint8_t *d = (uint8_t *)dst;

    while (len-- != 0u)
        *d++ = (uint8_t)value;
    return dst;
}

static void proc_payload_reset(struct tiny_process *p)
{
    uint32_t offset = (uint32_t)__builtin_offsetof(struct tiny_process, sig);

    mem_clear((uint8_t *)p + offset, (uint32_t)sizeof(*p) - offset);
    p->task_id = -1;
}

static int proc_set_state(struct tiny_process *p, uint8_t state)
{
    if (p->desc.state == state)
        return ERR_OK;
    if (!proc_state_transition_allowed(p->desc.state, state))
        return ERR_INVAL;
    p->desc.state = state;
    return ERR_OK;
}

static struct tiny_process *proc_alloc(uint32_t *pid_out)
{
    struct proc_desc *d = proc_table_alloc(&g_table);
    struct tiny_process *p;

    if (d == 0)
        return 0;
    p = (struct tiny_process *)d;
    proc_payload_reset(p);
    if (pid_out != 0)
        *pid_out = d->pid;
    return p;
}

void process_system_init(void)
{
    uint8_t i;

    mem_clear(g_procs, sizeof(g_procs));
    for (i = 0; i < TINY_PROC_MAX; i++)
        g_procs[i].task_id = -1;
    proc_table_init(&g_table, &g_procs[0].desc, TINY_PROC_MAX,
                    (uint32_t)sizeof(struct tiny_process));
}

int process_create(const char *name, task_entry_t entry, void *arg,
                   uint8_t priority, void *stack, size_t stack_size,
                   uint32_t parent_pid)
{
    struct tiny_process *proc;
    uint32_t pid = 0u;
    void *stack_base = stack;
    size_t size = stack_size;
    int task_id;

    proc = proc_alloc(&pid);
    if (proc == 0)
        return ERR_NO_SPACE;
    if (stack_base == 0) {
        stack_base = g_proc_stacks[proc->desc.slot];
        size = TINY_PROC_STACK_SIZE;
    }
    if (size == 0u) {
        (void)proc_table_release(&g_table, &proc->desc);
        return ERR_INVAL;
    }

    task_id = task_create(name, entry, arg, priority, stack_base, size);
    if (task_id < 0) {
        (void)proc_table_release(&g_table, &proc->desc);
        return task_id;
    }
    if (task_start((task_id_t)task_id) != ERR_OK) {
        (void)task_exit((task_id_t)task_id);
        (void)proc_table_release(&g_table, &proc->desc);
        return ERR_NOT_READY;
    }

    proc->desc.ppid = parent_pid;
    if (parent_pid != 0u) {
        struct tiny_process *parent = process_find(parent_pid);

        if (parent != 0) {
            proc->desc.parent = &parent->desc;
            proc->desc.pgid = parent->desc.pgid;
            proc->desc.sid = parent->desc.sid;
        }
    }
    proc->task_id = (int8_t)task_id;
    proc->stack = stack_base;
    proc->stack_size = size;
    (void)proc_set_state(proc, TINY_PROC_READY);
    (void)task_set_pid((task_id_t)task_id, pid);
    (void)process_fd_open_console(pid);
    (void)process_fd_open_console(pid);
    (void)process_fd_open_console(pid);
    proc->fd_count = 3u;
    return (int)pid;
}

int process_release(uint32_t pid)
{
    struct tiny_process *proc = process_find(pid);

    if (proc == 0 || proc->desc.state == TINY_PROC_UNUSED)
        return ERR_INVAL;
    if (proc->task_id >= 0)
        (void)task_exit((task_id_t)proc->task_id);
    proc->task_id = -1;
    return proc_table_release(&g_table, &proc->desc) == 0 ? ERR_OK : ERR_INVAL;
}

struct tiny_process *process_find(uint32_t pid)
{
    struct proc_desc *d = proc_table_find(&g_table, pid);

    return d != 0 ? (struct tiny_process *)d : 0;
}

struct tiny_process *process_current(void)
{
    int id = sched_current();
    const task_t *task;

    if (id < 0)
        return 0;
    task = task_get((task_id_t)id);
    if (task == 0 || task->pid == 0u)
        return 0;
    return process_find(task->pid);
}

uint32_t process_current_pid(void)
{
    struct tiny_process *proc = process_current();

    return proc != 0 ? proc->desc.pid : TINY_PID_NONE;
}

static void relocate_stack_words(trap_frame_t *frame, uintptr_t old_base,
                                 uintptr_t new_base, size_t size)
{
    uint32_t *regs = &frame->x1;
    uint8_t i;

    for (i = 0; i < 31u; i++) {
        uintptr_t value = (uintptr_t)regs[i];

        if (value >= old_base && value < old_base + size)
            regs[i] = (uint32_t)(value - old_base + new_base);
    }
}

trap_frame_t *process_fork_frame(trap_frame_t *frame)
{
    struct tiny_process *parent = process_current();
    struct tiny_process *child;
    task_t *parent_task;
    task_t *child_task;
    trap_frame_t *parent_frame;
    trap_frame_t *child_frame;
    uint32_t child_pid = 0u;
    uintptr_t delta;
    int parent_task_id;
    int child_task_id;

    if (parent == 0 || frame == 0)
        return frame;
    parent_task_id = sched_current();
    parent_task = task_get_mut((task_id_t)parent_task_id);
    if (parent_task == 0 || parent_task->sp == 0 ||
        parent_task->stack_size > TINY_PROC_STACK_SIZE)
        return frame;

    child = proc_alloc(&child_pid);
    if (child == 0)
        return frame;

    child_task_id = task_create("fork", parent_task->entry, parent_task->arg,
                                parent_task->priority,
                                g_proc_stacks[child->desc.slot],
                                parent_task->stack_size);
    if (child_task_id < 0) {
        (void)proc_table_release(&g_table, &child->desc);
        return frame;
    }
    if (task_start((task_id_t)child_task_id) != ERR_OK) {
        (void)task_exit((task_id_t)child_task_id);
        (void)proc_table_release(&g_table, &child->desc);
        return frame;
    }

    child->desc.ppid = parent->desc.pid;
    child->desc.parent = &parent->desc;
    child->desc.pgid = parent->desc.pgid;
    child->desc.sid = parent->desc.sid;
    child->task_id = (int8_t)child_task_id;
    child->stack = g_proc_stacks[child->desc.slot];
    child->stack_size = parent_task->stack_size;
    mem_copy(child->fds, parent->fds, sizeof(parent->fds));
    child->fd_count = parent->fd_count;
    proc_sig_inherit(&child->sig, &parent->sig);
    (void)proc_set_state(child, TINY_PROC_READY);
    (void)task_set_pid((task_id_t)child_task_id, child_pid);

    child_task = task_get_mut((task_id_t)child_task_id);
    if (child_task == 0) {
        (void)proc_table_release(&g_table, &child->desc);
        return frame;
    }

    mem_copy(child->stack, parent_task->stack, parent_task->stack_size);
    parent_frame = (trap_frame_t *)parent_task->sp;
    delta = (uintptr_t)child->stack - (uintptr_t)parent_task->stack;
    child_frame = (trap_frame_t *)((uintptr_t)parent_frame + delta);

    mem_copy(child_frame, parent_frame, sizeof(*child_frame));
    relocate_stack_words(child_frame, (uintptr_t)parent_task->stack,
                         (uintptr_t)child->stack, child->stack_size);
    child_frame->x10 = 0u;
    child_frame->mepc = parent_frame->mepc + 4u;
    child_task->sp = child_frame;

    parent_frame->x10 = child_pid;
    parent_frame->mepc += 4u;
    (void)proc_set_state(parent, TINY_PROC_RUNNING);
    return frame;
}

int process_mark_exit(uint32_t code)
{
    struct tiny_process *proc = process_current();
    int id = sched_current();

    if (proc != 0) {
        (void)proc_set_state(proc, TINY_PROC_ZOMBIE);
        proc->desc.exit_code = code;
        proc->sig.active_sig = 0u;
        proc->sig.in_handler = 0u;
    }
    if (id >= 0)
        (void)task_exit((task_id_t)id);
    return ERR_OK;
}

int process_exit_current(uint32_t code)
{
    (void)process_mark_exit(code);
    for (;;) {
        (void)task_yield();
    }
}

trap_frame_t *process_sigreturn_frame(trap_frame_t *frame)
{
    struct tiny_process *proc = process_current();

    if (proc == 0 || proc->sig.active_sig == 0u)
        return frame;
    mem_copy(frame, &proc->saved_frame, sizeof(*frame));
    (void)proc_sig_leave(&proc->sig);
    return frame;
}

extern void task_bootstrap(void);

trap_frame_t *process_exec_frame(trap_frame_t *frame, void (*entry)(void *),
                                 void *arg)
{
    struct tiny_process *proc = process_current();
    task_t *task;
    int id = sched_current();

    if (proc == 0 || frame == 0 || entry == 0 || id < 0)
        return frame;
    task = task_get_mut((task_id_t)id);
    if (task == 0)
        return frame;

    proc->sig.active_sig = 0u;
    proc->sig.in_handler = 0u;
    mem_clear(frame, sizeof(*frame));
    frame->x2 = (uint32_t)(uintptr_t)task->stack_top;
    frame->x10 = (uint32_t)(uintptr_t)arg;
    frame->x11 = (uint32_t)(uintptr_t)entry;
    frame->mepc = (uint32_t)(uintptr_t)task_bootstrap;
    frame->mstatus = (3u << 11) | (1u << 3);
    task->sp = frame;
    (void)proc_set_state(proc, TINY_PROC_RUNNING);
    return frame;
}

int process_wait(uint32_t pid, uint32_t *exit_code)
{
    struct tiny_process *parent = process_current();
    struct tiny_process *child = 0;
    struct proc_desc *first = 0;
    int current;

    if (parent == 0)
        return ERR_INVAL;
    current = sched_current();

    for (;;) {
        struct proc_desc *d;

        d = proc_table_wait_scan(&g_table, parent->desc.pid, pid, 0u, &first);
        child = d != 0 ? (struct tiny_process *)d : 0;
        if (child == 0 || first == 0)
            return ERR_INVAL;
        if (child->desc.state == TINY_PROC_ZOMBIE)
            break;
        (void)task_sleep((task_id_t)current, 1u);
        (void)task_yield();
    }

    if (exit_code != 0)
        *exit_code = child->desc.exit_code;
    {
        uint32_t child_pid = child->desc.pid;
        (void)process_release(child_pid);
        return (int)child_pid;
    }
}

int process_kill(uint32_t pid, uint32_t sig)
{
    struct tiny_process *proc = process_find(pid);

    if (proc == 0 || sig == 0u || sig > TINY_SIG_MAX)
        return ERR_INVAL;
    if (proc_sig_send(&proc->sig, sig) != 0)
        return ERR_INVAL;
    if (proc_sig_fatal_default(sig) &&
        (proc->sig.blocked & PROC_SIG_BIT(sig)) == 0u) {
        (void)proc_set_state(proc, TINY_PROC_ZOMBIE);
        proc->desc.exit_code = PROC_EXIT_STATUS(sig);
        if (proc->task_id >= 0)
            (void)task_exit((task_id_t)proc->task_id);
    }
    return ERR_OK;
}

int process_signal_pending(uint32_t pid)
{
    struct tiny_process *proc = process_find(pid);

    if (proc == 0)
        return ERR_INVAL;
    return (int)proc_sig_pending(&proc->sig);
}

int process_setpgid(uint32_t pid, uint32_t pgid)
{
    struct tiny_process *proc = process_find(pid);

    if (proc == 0 || pgid == 0u)
        return ERR_INVAL;
    proc->desc.pgid = pgid;
    return ERR_OK;
}

uint32_t process_getpgid(uint32_t pid)
{
    struct tiny_process *proc = process_find(pid);

    return proc != 0 ? proc->desc.pgid : 0u;
}

uint32_t process_getsid(uint32_t pid)
{
    struct tiny_process *proc = process_find(pid);

    return proc != 0 ? proc->desc.sid : 0u;
}

int process_sigmask(uint32_t pid, uint32_t mask)
{
    struct tiny_process *proc = process_find(pid);

    if (proc == 0)
        return ERR_INVAL;
    return proc_sig_mask_set(&proc->sig, PROC_SIG_SETMASK, mask) == 0
               ? ERR_OK
               : ERR_INVAL;
}

int process_sigaction(uint32_t pid, uint32_t sig, uint32_t handler)
{
    struct tiny_process *proc = process_find(pid);

    if (proc == 0)
        return ERR_INVAL;
    return proc_sig_set_handler(&proc->sig, sig, handler, 0u) == 0
               ? ERR_OK
               : ERR_INVAL;
}

static void signal_return_stub(void)
{
#ifdef __riscv
    register uint32_t a0 asm("a0") = 0u;
    register uint32_t a7 asm("a7") = TINY_SYS_SIGRETURN;

    __asm__ volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
#endif
    for (;;)
        __asm__ volatile("nop");
}

int process_check_signals(trap_frame_t *frame)
{
    struct tiny_process *proc = process_current();
    uint32_t sig;

    if (proc == 0 || frame == 0 || proc->sig.in_handler != 0u)
        return 0;
    sig = proc_sig_peek_unblocked(&proc->sig);
    if (sig == 0u)
        return 0;
    (void)proc_sig_clear(&proc->sig, sig);

    if (proc_sig_handler(&proc->sig, sig) > PROC_SIG_IGN) {
        proc->saved_frame = *frame;
        (void)proc_sig_enter(&proc->sig, sig);
        frame->x1 = (uint32_t)(uintptr_t)signal_return_stub;
        frame->x10 = sig;
        frame->mepc = proc_sig_handler(&proc->sig, sig);
        return 1;
    }
    if (proc_sig_fatal_default(sig)) {
        (void)process_mark_exit(PROC_EXIT_STATUS(sig));
        return 1;
    }
    return 0;
}

int process_fd_open_console(uint32_t pid)
{
    struct tiny_process *proc = process_find(pid);
    uint8_t i;

    if (proc == 0)
        return ERR_INVAL;
    for (i = 0; i < TINY_FD_MAX; i++) {
        if (proc->fds[i].kind == TINY_FD_UNUSED) {
            proc->fds[i].kind = TINY_FD_CONSOLE;
            proc->fds[i].pipe = -1;
            if (i + 1u > proc->fd_count)
                proc->fd_count = (uint8_t)(i + 1u);
            return (int)i;
        }
    }
    return ERR_NO_SPACE;
}

int process_fd_close(uint32_t pid, int fd)
{
    struct tiny_process *proc = process_find(pid);

    if (proc == 0 || fd < 0 || fd >= (int)TINY_FD_MAX)
        return ERR_INVAL;
    if (proc->fds[fd].kind == TINY_FD_UNUSED)
        return ERR_INVAL;
    proc->fds[fd].kind = TINY_FD_UNUSED;
    proc->fds[fd].pipe = -1;
    return ERR_OK;
}

int process_fd_write(uint32_t pid, int fd, const char *data, size_t len)
{
    struct tiny_process *proc = process_find(pid);
    size_t i;

    if (proc == 0 || fd < 0 || fd >= (int)TINY_FD_MAX || data == 0)
        return ERR_INVAL;
    if (proc->fds[fd].kind != TINY_FD_CONSOLE)
        return ERR_INVAL;
    for (i = 0; i < len; i++)
        uart_putc(data[i]);
    return (int)len;
}

int tiny_fork(void)
{
#ifdef __riscv
    register uint32_t a0 asm("a0") = 0u;
    register uint32_t a7 asm("a7") = TINY_SYS_FORK;

    __asm__ volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
    return (int)a0;
#else
    return ERR_NOT_READY;
#endif
}

int tiny_getpid(void)
{
#ifdef __riscv
    register uint32_t a0 asm("a0") = 0u;
    register uint32_t a7 asm("a7") = TINY_SYS_GETPID;

    __asm__ volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
    return (int)a0;
#else
    return (int)process_current_pid();
#endif
}

void tiny_exit(int code)
{
#ifdef __riscv
    register uint32_t a0 asm("a0") = (uint32_t)code;
    register uint32_t a7 asm("a7") = TINY_SYS_EXIT;

    __asm__ volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
#else
    (void)code;
#endif
    for (;;)
        (void)task_yield();
}

int tiny_exec(void (*entry)(void *), void *arg)
{
#ifdef __riscv
    register uint32_t a0 asm("a0") = (uint32_t)(uintptr_t)entry;
    register uint32_t a1 asm("a1") = (uint32_t)(uintptr_t)arg;
    register uint32_t a7 asm("a7") = TINY_SYS_EXEC;

    __asm__ volatile("ecall" : "+r"(a0), "+r"(a1) : "r"(a7) : "memory");
    return (int)a0;
#else
    (void)entry;
    (void)arg;
    return ERR_NOT_READY;
#endif
}
