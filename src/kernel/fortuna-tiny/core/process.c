#include "process.h"

#include "config.h"
#include "error.h"
#include "task.h"
#include "uart.h"

static struct tiny_process g_procs[TINY_PROC_MAX];
static uint8_t g_proc_stacks[TINY_PROC_MAX][TINY_PROC_STACK_SIZE]
    __attribute__((aligned(16)));
static uint8_t g_proc_count;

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

static uint8_t lowest_signal(uint32_t bits)
{
    uint8_t sig = 1u;

    while (sig <= TINY_SIG_MAX) {
        if ((bits & (1u << sig)) != 0u)
            return sig;
        sig++;
    }
    return 0u;
}

static int signal_fatal(uint32_t sig)
{
    return sig == TINY_SIGKILL || sig == TINY_SIGTERM;
}

static struct tiny_process *process_slot_alloc(uint32_t *pid_out)
{
    uint8_t i;

    for (i = 0; i < TINY_PROC_MAX; i++) {
        if (g_procs[i].state != TINY_PROC_UNUSED)
            continue;
        mem_clear(&g_procs[i], sizeof(g_procs[i]));
        g_procs[i].slot = i;
        g_procs[i].pid = (uint32_t)i + 1u;
        g_procs[i].task_id = -1;
        g_procs[i].state = TINY_PROC_READY;
        g_proc_count++;
        if (pid_out != 0)
            *pid_out = g_procs[i].pid;
        return &g_procs[i];
    }
    return 0;
}

void process_system_init(void)
{
    uint8_t i;

    mem_clear(g_procs, sizeof(g_procs));
    for (i = 0; i < TINY_PROC_MAX; i++) {
        g_procs[i].slot = i;
        g_procs[i].task_id = -1;
    }
    g_proc_count = 0u;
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

    proc = process_slot_alloc(&pid);
    if (proc == 0)
        return ERR_NO_SPACE;
    if (stack_base == 0) {
        stack_base = g_proc_stacks[proc->slot];
        size = TINY_PROC_STACK_SIZE;
    }
    if (size == 0u) {
        proc->state = TINY_PROC_UNUSED;
        g_proc_count--;
        return ERR_INVAL;
    }

    task_id = task_create(name, entry, arg, priority, stack_base, size);
    if (task_id < 0) {
        proc->state = TINY_PROC_UNUSED;
        g_proc_count--;
        return task_id;
    }
    if (task_start((task_id_t)task_id) != ERR_OK) {
        proc->state = TINY_PROC_UNUSED;
        g_proc_count--;
        return ERR_NOT_READY;
    }

    proc->ppid = parent_pid;
    proc->pgid = pid;
    proc->sid = pid;
    if (parent_pid != 0u) {
        struct tiny_process *parent = process_find(parent_pid);

        if (parent != 0) {
            proc->pgid = parent->pgid;
            proc->sid = parent->sid;
        }
    }
    proc->task_id = (int8_t)task_id;
    proc->stack = stack_base;
    proc->stack_size = size;
    proc->exit_code = 0u;
    (void)task_set_pid((task_id_t)task_id, (uint8_t)pid);
    (void)process_fd_open_console(pid);
    (void)process_fd_open_console(pid);
    (void)process_fd_open_console(pid);
    proc->fd_count = 3u;
    return (int)pid;
}

int process_release(uint32_t pid)
{
    struct tiny_process *proc = process_find(pid);

    if (proc == 0 || proc->state == TINY_PROC_UNUSED)
        return ERR_INVAL;
    if (proc->task_id >= 0)
        (void)task_exit((task_id_t)proc->task_id);
    proc->state = TINY_PROC_UNUSED;
    proc->task_id = -1;
    if (g_proc_count > 0u)
        g_proc_count--;
    return ERR_OK;
}

struct tiny_process *process_find(uint32_t pid)
{
    uint8_t i;

    if (pid == TINY_PID_NONE)
        return 0;
    for (i = 0; i < TINY_PROC_MAX; i++) {
        if (g_procs[i].state != TINY_PROC_UNUSED && g_procs[i].pid == pid)
            return &g_procs[i];
    }
    return 0;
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

    return proc != 0 ? proc->pid : TINY_PID_NONE;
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

    child = process_slot_alloc(&child_pid);
    if (child == 0)
        return frame;

    child_task_id = task_create("fork", parent_task->entry, parent_task->arg,
                                parent_task->priority,
                                g_proc_stacks[child->slot],
                                parent_task->stack_size);
    if (child_task_id < 0) {
        child->state = TINY_PROC_UNUSED;
        g_proc_count--;
        return frame;
    }
    if (task_start((task_id_t)child_task_id) != ERR_OK) {
        child->state = TINY_PROC_UNUSED;
        g_proc_count--;
        return frame;
    }

    child->ppid = parent->pid;
    child->pgid = parent->pgid;
    child->sid = parent->sid;
    child->task_id = (int8_t)child_task_id;
    child->stack = g_proc_stacks[child->slot];
    child->stack_size = parent_task->stack_size;
    child->exit_code = 0u;
    mem_copy(child->fds, parent->fds, sizeof(parent->fds));
    mem_clear(&child->saved_frame, sizeof(child->saved_frame));
    child->sig_blocked = parent->sig_blocked;
    mem_copy(child->sig_handler, parent->sig_handler,
             sizeof(parent->sig_handler));
    child->fd_count = parent->fd_count;
    (void)task_set_pid((task_id_t)child_task_id, (uint8_t)child_pid);

    child_task = task_get_mut((task_id_t)child_task_id);
    if (child_task == 0) {
        child->state = TINY_PROC_UNUSED;
        g_proc_count--;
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
    parent->state = TINY_PROC_RUNNING;
    return frame;
}

int process_mark_exit(uint32_t code)
{
    struct tiny_process *proc = process_current();
    int id = sched_current();

    if (proc != 0) {
        proc->state = TINY_PROC_ZOMBIE;
        proc->exit_code = code;
        proc->sig_active = 0u;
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

    if (proc == 0 || !proc->sig_active)
        return frame;
    mem_copy(frame, &proc->saved_frame, sizeof(*frame));
    proc->sig_active = 0u;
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

    proc->sig_active = 0u;
    mem_clear(frame, sizeof(*frame));
    frame->x2 = (uint32_t)(uintptr_t)task->stack_top;
    frame->x10 = (uint32_t)(uintptr_t)arg;
    frame->x11 = (uint32_t)(uintptr_t)entry;
    frame->mepc = (uint32_t)(uintptr_t)task_bootstrap;
    frame->mstatus = (3u << 11) | (1u << 3);
    task->sp = frame;
    proc->state = TINY_PROC_RUNNING;
    return frame;
}

int process_wait(uint32_t pid, uint32_t *exit_code)
{
    struct tiny_process *parent = process_current();
    struct tiny_process *child = 0;
    int current;

    if (parent == 0)
        return ERR_INVAL;
    current = sched_current();

    for (;;) {
        uint8_t i;
        child = 0;
        for (i = 0; i < TINY_PROC_MAX; i++) {
            if (g_procs[i].state != TINY_PROC_UNUSED &&
                g_procs[i].ppid == parent->pid &&
                (pid == 0u || g_procs[i].pid == pid)) {
                child = &g_procs[i];
                break;
            }
        }
        if (child == 0)
            return ERR_INVAL;
        if (child->state == TINY_PROC_ZOMBIE)
            break;
        (void)task_sleep((task_id_t)current, 1u);
        (void)task_yield();
    }

    if (exit_code != 0)
        *exit_code = child->exit_code;
    {
        uint32_t child_pid = child->pid;
        (void)process_release(child_pid);
        return (int)child_pid;
    }
}

int process_kill(uint32_t pid, uint32_t sig)
{
    struct tiny_process *proc = process_find(pid);

    if (proc == 0 || sig == 0u || sig > TINY_SIG_MAX)
        return ERR_INVAL;
    proc->pending |= (1u << sig);
    if (signal_fatal(sig) &&
        (sig == TINY_SIGKILL || (proc->sig_blocked & (1u << sig)) == 0u)) {
        proc->state = TINY_PROC_ZOMBIE;
        proc->exit_code = 128u + sig;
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
    return (int)proc->pending;
}

int process_setpgid(uint32_t pid, uint32_t pgid)
{
    struct tiny_process *proc = process_find(pid);

    if (proc == 0 || pgid == 0u)
        return ERR_INVAL;
    proc->pgid = pgid;
    return ERR_OK;
}

uint32_t process_getpgid(uint32_t pid)
{
    struct tiny_process *proc = process_find(pid);

    return proc != 0 ? proc->pgid : 0u;
}

uint32_t process_getsid(uint32_t pid)
{
    struct tiny_process *proc = process_find(pid);

    return proc != 0 ? proc->sid : 0u;
}

int process_sigmask(uint32_t pid, uint32_t mask)
{
    struct tiny_process *proc = process_find(pid);

    if (proc == 0)
        return ERR_INVAL;
    proc->sig_blocked = mask & 0x7ffffffeu;
    return ERR_OK;
}

int process_sigaction(uint32_t pid, uint32_t sig, uint32_t handler)
{
    struct tiny_process *proc = process_find(pid);

    if (proc == 0 || sig == 0u || sig > TINY_SIG_MAX)
        return ERR_INVAL;
    if (sig == TINY_SIGKILL)
        return ERR_INVAL;
    proc->sig_handler[sig] = handler;
    return ERR_OK;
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
    uint32_t deliver;
    uint8_t sig;

    if (proc == 0 || frame == 0 || proc->sig_active)
        return 0;
    deliver = proc->pending & ~proc->sig_blocked & 0x7ffffffeu;
    if (deliver == 0u)
        return 0;
    sig = lowest_signal(deliver);
    proc->pending &= ~(1u << sig);

    if (proc->sig_handler[sig] != 0u &&
        proc->sig_handler[sig] != 1u) {
        proc->saved_frame = *frame;
        proc->sig_active = 1u;
        frame->x1 = (uint32_t)(uintptr_t)signal_return_stub;
        frame->x10 = sig;
        frame->mepc = proc->sig_handler[sig];
        return 1;
    }
    if (signal_fatal(sig)) {
        (void)process_mark_exit(128u + sig);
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