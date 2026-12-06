#include "syscall.h"

#include "block_cache.h"
#include "drivers/uart.h"
#include "fd.h"
#include "fortunafs.h"
#include "net/bt.h"
#include "net/net.h"
#include "process.h"
#include "sched.h"
#include "tty.h"
#include "types.h"
#include "vfs.h"
#include "vm.h"

#define USER_BASE 0x81000000u
#define USER_CODE_END VM_USER_CODE_END
#define USER_END VM_USER_TOP
#define USER_CODE 0x81000000u
#define USER_CODE_PAGE 4096u
#define USER_EXEC_HEADER 4u
#define USER_EXEC_ENTRY (USER_CODE + USER_EXEC_HEADER)
#define SSTATUS_SPIE (1u << 5)
#define SSTATUS_SUM (1u << 18)

/*
 * 用户指针只接受代码页和栈页。F003.24 的 guard 页在两者之间，
 * 故意不映射；内核访问它会得到 S-mode 页错误，所以必须先挡在 syscall 入口。
 */
static int user_range_ok(u32 ptr, u32 len)
{
    u32 end = ptr + len;

    if (end < ptr)
        return 0;
    if (ptr >= USER_BASE && end <= USER_CODE_END)
        return 1;
    if (ptr >= VM_USER_STACK_BASE && end <= USER_END)
        return 1;
    return 0;
}

static int user_stack_range_ok(u32 ptr, u32 len)
{
    u32 end = ptr + len;

    if (end < ptr)
        return 0;
    return ptr >= VM_USER_STACK_BASE && end <= VM_USER_TOP;
}

static int user_string_ok(u32 ptr)
{
    u32 i;

    if (!user_range_ok(ptr, 1))
        return 0;
    for (i = 0; i < 256u; i++) {
        u32 p = ptr + i;

        if (!user_range_ok(p, 1))
            return 0;
        if (((volatile u8 *)p)[0] == 0)
            return 1;
    }
    return 0;
}

static int copy_user_string(u32 ptr, char *out, u32 cap)
{
    u32 i;

    if (out == 0 || cap == 0 || !user_string_ok(ptr))
        return -1;
    for (i = 0; i < cap; i++) {
        u8 c = ((volatile u8 *)ptr)[i];

        if (c == 0) {
            out[i] = '\0';
            return 0;
        }
        out[i] = (char)c;
    }
    out[cap - 1u] = '\0';
    return -1;
}

static struct fd_table *current_fd_table(void)
{
    struct process *p = process_current();

    return p != 0 ? &p->fds : 0;
}

static int current_fd_is_tty(int fd)
{
    struct process *p = process_current();

    if (p == 0 || fd < 0 || (u32)fd >= FD_MAX)
        return 0;
    return p->fds.entries[fd].used &&
           p->fds.entries[fd].type == FD_TYPE_TTY;
}

static void sys_write(struct trap_frame *frame)
{
    u32 ptr = frame->regs[9];
    u32 len = frame->regs[10];

    if (!user_range_ok(ptr, len)) {
        frame->regs[9] = (u32)-1;
        return;
    }
    if (tty_check_write(process_current()) != 0) {
        frame->regs[9] = (u32)-3;
        return;
    }

    tty_write((const char *)ptr, len);

    frame->regs[9] = len;
}

static void sys_read(struct trap_frame *frame)
{
    u32 ptr = frame->regs[9];
    u32 cap = frame->regs[10];
    int n;

    if (cap == 0 || !user_range_ok(ptr, cap)) {
        frame->regs[9] = (u32)-1;
        return;
    }
    if (tty_check_read(process_current()) != 0) {
        frame->regs[9] = (u32)-3;
        return;
    }

    n = tty_read_line((char *)ptr, cap);
    frame->regs[9] = (u32)n;
}

static void sys_open(struct trap_frame *frame)
{
    u32 ptr = frame->regs[9];
    u32 flags = frame->regs[10];
    struct fd_table *fds = current_fd_table();
    char path[VFS_NAME_MAX + 1];

    if (fds == 0 || copy_user_string(ptr, path, sizeof(path)) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    frame->regs[9] = (u32)fd_open(fds, path, flags);
}

static void sys_close(struct trap_frame *frame)
{
    struct fd_table *fds = current_fd_table();
    struct pipe *w;
    int rc;

    if (fds == 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    w = fd_pipe_ptr(fds, (int)frame->regs[9]);
    rc = fd_close(fds, (int)frame->regs[9]);
    if (rc == 0 && w != 0) {
        /* 关掉一端会改变 EOF / EPIPE 条件，把两边的等待者都叫醒重查。 */
        (void)sched_wake_waiters(SCHED_WAIT_PIPE_READ, w);
        (void)sched_wake_waiters(SCHED_WAIT_PIPE_WRITE, w);
    }
    frame->regs[9] = (u32)rc;
}

static void sys_pipe(struct trap_frame *frame)
{
    u32 ptr = frame->regs[9];
    struct fd_table *fds = current_fd_table();
    int fds_out[2];

    if (fds == 0 || !user_range_ok(ptr, 2u * sizeof(u32)) ||
        fd_pipe(fds, fds_out) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    ((volatile u32 *)ptr)[0] = (u32)fds_out[0];
    ((volatile u32 *)ptr)[1] = (u32)fds_out[1];
    frame->regs[9] = 0;
}

static void sys_dup(struct trap_frame *frame)
{
    struct fd_table *fds = current_fd_table();

    frame->regs[9] = fds != 0 ? (u32)fd_dup(fds, (int)frame->regs[9]) :
                                (u32)-1;
}

static void sys_dup2(struct trap_frame *frame)
{
    struct fd_table *fds = current_fd_table();

    frame->regs[9] = fds != 0 ?
                     (u32)fd_dup2(fds, (int)frame->regs[9],
                                  (int)frame->regs[10]) : (u32)-1;
}

static void sys_fd_read(struct trap_frame *frame)
{
    u32 fd = frame->regs[9];
    u32 ptr = frame->regs[10];
    u32 len = frame->regs[11];
    struct fd_table *fds = current_fd_table();
    struct pipe *w;
    int blocked = 0;
    int n;

    if (fds == 0 || !user_range_ok(ptr, len)) {
        frame->regs[9] = (u32)-1;
        return;
    }
    if (current_fd_is_tty((int)fd) &&
        tty_check_read(process_current()) != 0) {
        frame->regs[9] = (u32)-3;
        return;
    }
    for (;;) {
        if (blocked &&
            process_signal_interrupt_pending(process_current()) != 0) {
            frame->regs[9] = (u32)-3;
            return;
        }
        n = fd_read(fds, (int)fd, (void *)ptr, len);
        if (n != PIPE_WOULD_BLOCK)
            break;
        blocked = 1;
        if (process_signal_interrupt_pending(process_current()) != 0) {
            frame->regs[9] = (u32)-3;
            return;
        }
        /*
         * 管道读端挂到 (pipe, READ) 上等写者唤醒；写者写成功后调
         * sched_wake_waiters。非管道 fd 保持原来的一拍轮询语义。
         * trap 入口已关中断，检查与阻塞之间没有别人能插入。
         */
        w = fd_pipe_ptr(fds, (int)fd);
        if (w != 0)
            (void)sched_block_on(process_current(), SCHED_WAIT_PIPE_READ,
                                 w, SCHED_WAIT_TIMEOUT);
        else
            thread_sleep(1);
    }
    if (n > 0) {
        /* 读走字节腾出空位：叫醒等这个管道空间的写端。 */
        w = fd_pipe_ptr(fds, (int)fd);
        if (w != 0)
            (void)sched_wake_waiters(SCHED_WAIT_PIPE_WRITE, w);
    }
    frame->regs[9] = (u32)n;
}

static void sys_fd_write(struct trap_frame *frame)
{
    u32 fd = frame->regs[9];
    u32 ptr = frame->regs[10];
    u32 len = frame->regs[11];
    struct fd_table *fds = current_fd_table();
    struct pipe *w;
    int blocked = 0;
    int n;

    if (fds == 0 || !user_range_ok(ptr, len)) {
        frame->regs[9] = (u32)-1;
        return;
    }
    if (current_fd_is_tty((int)fd) &&
        tty_check_write(process_current()) != 0) {
        frame->regs[9] = (u32)-3;
        return;
    }
    for (;;) {
        if (blocked &&
            process_signal_interrupt_pending(process_current()) != 0) {
            frame->regs[9] = (u32)-3;
            return;
        }
        n = fd_write(fds, (int)fd, (const void *)ptr, len);
        if (n != PIPE_WOULD_BLOCK)
            break;
        blocked = 1;
        if (process_signal_interrupt_pending(process_current()) != 0) {
            frame->regs[9] = (u32)-3;
            return;
        }
        /* 管道满：挂到 (pipe, WRITE) 上，等读端消费后唤醒。 */
        w = fd_pipe_ptr(fds, (int)fd);
        if (w == 0 ||
            sched_block_on(process_current(), SCHED_WAIT_PIPE_WRITE,
                           w, SCHED_WAIT_TIMEOUT) != 0)
            thread_sleep(1);
    }
    if (n == PIPE_NO_READER) {
        (void)process_signal_send(process_current(), FORTUNA_SIGPIPE);
        frame->regs[9] = (u32)FORTUNA_EPIPE;
        return;
    }
    if (n > 0) {
        /* 数据进管道：叫醒挂在这个管道上的读端。 */
        w = fd_pipe_ptr(fds, (int)fd);
        if (w != 0)
            (void)sched_wake_waiters(SCHED_WAIT_PIPE_READ, w);
    }
    frame->regs[9] = (u32)n;
}

static void sys_fd_seek(struct trap_frame *frame)
{
    u32 fd = frame->regs[9];
    u32 offset = frame->regs[10];
    struct fd_table *fds = current_fd_table();

    frame->regs[9] = fds != 0 ? (u32)fd_seek(fds, (int)fd, offset) :
                                (u32)-1;
}

static void sys_vfs_info(struct trap_frame *frame)
{
    u32 index = frame->regs[9];
    u32 name = frame->regs[10];
    u32 cap = frame->regs[11];
    const struct vfs_node *node = vfs_at(index);
    u32 i;
    u32 n = 0;

    if (node == 0 || cap == 0 || !user_range_ok(name, cap)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    while (node->name[n] != '\0' && n + 1u < cap)
        n++;
    for (i = 0; i < n; i++)
        ((volatile u8 *)name)[i] = (u8)node->name[i];
    ((volatile u8 *)name)[n] = '\0';
    frame->regs[9] = node->size;
}

static void sys_vfs_open(struct trap_frame *frame)
{
    u32 path = frame->regs[9];
    const struct vfs_node *node;
    u32 i;

    if (!user_string_ok(path)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    node = vfs_lookup((const char *)path);
    if (node == 0) {
        frame->regs[9] = (u32)-1;
        return;
    }

    for (i = 0; i < vfs_capacity(); i++) {
        if (vfs_at(i) == node) {
            frame->regs[9] = i;
            return;
        }
    }
    frame->regs[9] = (u32)-1;
}

static void sys_vfs_read(struct trap_frame *frame)
{
    u32 index = frame->regs[9];
    u32 offset = frame->regs[10];
    u32 ptr = frame->regs[11];
    u32 cap = frame->regs[12];
    const struct vfs_node *node = vfs_at(index);
    int count;

    if (node == 0 || !user_range_ok(ptr, cap)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    count = vfs_read_node(node, offset, (void *)ptr, cap);
    frame->regs[9] = (u32)count;
}

static void sys_vfs_write(struct trap_frame *frame)
{
    u32 index = frame->regs[9];
    u32 offset = frame->regs[10];
    u32 ptr = frame->regs[11];
    u32 len = frame->regs[12];
    const struct vfs_node *node = vfs_at(index);
    int count;

    if (node == 0 || !user_range_ok(ptr, len)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    count = vfs_write_node(node, offset, (const void *)ptr, len);
    frame->regs[9] = (u32)count;
}

static void sys_block_stat(struct trap_frame *frame)
{
    u32 which = frame->regs[9];

    switch (which) {
    case 0:
        frame->regs[9] = block_cache_hits();
        break;
    case 1:
        frame->regs[9] = block_cache_misses();
        break;
    case 2:
        frame->regs[9] = block_cache_writes();
        break;
    default:
        frame->regs[9] = (u32)-1;
        break;
    }
}

static void sys_vfs_create(struct trap_frame *frame)
{
    u32 ptr = frame->regs[9];
    char path[VFS_NAME_MAX + 1];

    if (copy_user_string(ptr, path, sizeof(path)) != 0 ||
        fortunafs_create(path) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    frame->regs[9] = 0;
}

static void sys_vfs_remove(struct trap_frame *frame)
{
    u32 ptr = frame->regs[9];
    char path[VFS_NAME_MAX + 1];

    if (copy_user_string(ptr, path, sizeof(path)) != 0 ||
        fortunafs_remove(path) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    frame->regs[9] = 0;
}

static void sys_vfs_rename(struct trap_frame *frame)
{
    u32 old_ptr = frame->regs[9];
    u32 new_ptr = frame->regs[10];
    char old_path[VFS_NAME_MAX + 1];
    char new_path[VFS_NAME_MAX + 1];

    if (copy_user_string(old_ptr, old_path, sizeof(old_path)) != 0 ||
        copy_user_string(new_ptr, new_path, sizeof(new_path)) != 0 ||
        fortunafs_rename(old_path, new_path) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    frame->regs[9] = 0;
}

static void sys_vfs_append(struct trap_frame *frame)
{
    u32 index = frame->regs[9];
    u32 ptr = frame->regs[10];
    u32 len = frame->regs[11];
    const struct vfs_node *node = vfs_at(index);
    int count;

    if (node == 0 || !user_range_ok(ptr, len)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    count = vfs_append_node(node, (const void *)ptr, len);
    frame->regs[9] = (u32)count;
}

static void sys_vfs_truncate(struct trap_frame *frame)
{
    u32 index = frame->regs[9];
    u32 size = frame->regs[10];
    const struct vfs_node *node = vfs_at(index);

    if (node == 0 || vfs_truncate_node(node, size) != 0 ||
        vfs_set_size(index, size) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    frame->regs[9] = 0;
}

static void sys_exec(struct trap_frame *frame)
{
    u32 path = frame->regs[9];
    const struct vfs_node *node;
    struct process *p = process_current();
    u8 *code = (u8 *)USER_CODE;
    static u8 image[USER_CODE_PAGE];
    int count;
    u32 i;

    if (p == 0 || !p->vm.used || !user_string_ok(path)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    node = vfs_lookup((const char *)path);
    if (node == 0 || node->size <= USER_EXEC_HEADER ||
        node->size > USER_CODE_PAGE) {
        frame->regs[9] = (u32)-1;
        return;
    }

    count = vfs_read_node(node, 0, image, node->size);
    if (count != (int)node->size) {
        frame->regs[9] = (u32)-1;
        return;
    }
    if (image[0] != 'F' || image[1] != 'E' ||
        image[2] != 'X' || image[3] != 'E') {
        frame->regs[9] = (u32)-1;
        return;
    }

    if (vm_space_code_writable(&p->vm) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    /* 代码页整页先清零，再铺映像。 */
    for (i = 0; i < USER_CODE_PAGE; i++)
        code[i] = 0;
    for (i = USER_EXEC_HEADER; i < node->size; i++)
        code[i] = image[i];
    (void)vm_space_code_executable(&p->vm);
    (void)process_signal_reset(p);

    for (i = 0; i < sizeof(frame->regs) / sizeof(frame->regs[0]); i++)
        frame->regs[i] = 0;
    frame->regs[1] = VM_USER_TOP;
    frame->sepc = USER_EXEC_ENTRY;
    frame->sstatus = SSTATUS_SPIE | SSTATUS_SUM;
}

static void sys_thread_stat(struct trap_frame *frame){
    u32 index = frame->regs[9];
    u8 priority;
    u8 state;

    if (!sched_thread_info(index, &priority, &state)) {
        frame->regs[9] = (u32)-1;
        return;
    }
    frame->regs[9] = ((u32)priority << 8) | state;
}

static void sys_getpid(struct trap_frame *frame)
{
    struct process *p = process_current();

    frame->regs[9] = p != 0 ? p->desc.pid : (u32)-1;
}

static void sys_sched_wait_stats(struct trap_frame *frame)
{
    u32 ptr = frame->regs[9];
    u32 event = 0;
    u32 timeout = 0;

    if (!user_range_ok(ptr, 2u * sizeof(u32))) {
        frame->regs[9] = (u32)-1;
        return;
    }
    sched_wake_stats(&event, &timeout);
    ((volatile u32 *)ptr)[0] = event;
    ((volatile u32 *)ptr)[1] = timeout;
    frame->regs[9] = 0;
}

/*
 * 目标解析：pid == 0 表示自己，否则只接受自己或自己的直接子进程。
 * 子进程用 wait 扫描来找，所以已停止和已退出的子进程也能读到。
 */
static struct process *target_process(u32 pid)
{
    struct process *self = process_current();

    if (self == 0)
        return 0;
    if (pid == 0 || pid == self->desc.pid)
        return self;
    return process_wait_scan(self, pid, 0, 0);
}

static void sys_getpriority(struct trap_frame *frame)
{
    struct process *p = target_process(frame->regs[9]);
    u8 prio = 0;

    if (p == 0 || sched_get_priority(p, &prio) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    frame->regs[9] = prio;
}

static void sys_setpriority(struct trap_frame *frame)
{
    struct process *p = target_process(frame->regs[9]);
    u32 prio = frame->regs[10];

    /* 越界检查必须在转成 u8 之前做，否则 256 会截成 0 混过去。 */
    if (p == 0 || prio >= FORTUNA_RT_PRIORITY ||
        sched_set_priority(p, (u8)prio) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    frame->regs[9] = 0;
}

static void sys_proc_cpu_ticks(struct trap_frame *frame)
{
    struct process *p = target_process(frame->regs[9]);

    frame->regs[9] = p != 0 ? p->utime : (u32)-1;
}

static void sys_sched_stats(struct trap_frame *frame)
{
    u32 switches = 0;
    u32 fair = 0;
    u32 slices = 0;
    u32 wake_preempts = 0;
    u32 tick_wakes = 0;

    sched_stats(&switches, &fair, &slices, &wake_preempts, &tick_wakes);
    switch (frame->regs[9]) {
    case 0:
        frame->regs[9] = switches;
        break;
    case 1:
        frame->regs[9] = fair;
        break;
    case 2:
        frame->regs[9] = slices;
        break;
    case 3:
        frame->regs[9] = wake_preempts;
        break;
    case 4:
        frame->regs[9] = tick_wakes;
        break;
    default:
        frame->regs[9] = (u32)-1;
        break;
    }
}

static void sys_thread_pid(struct trap_frame *frame)
{
    frame->regs[9] = sched_thread_pid(frame->regs[9]);
}

static void sys_proc_state(struct trap_frame *frame)
{
    frame->regs[9] = sched_thread_proc_state(frame->regs[9]);
}

static void sys_proc_blocks(struct trap_frame *frame)
{
    frame->regs[9] = sched_thread_proc_blocks(frame->regs[9]);
}


static int child_reap(struct process *child, u32 *pid, u32 *code)
{
    if (child == 0 || child->desc.state != PROCESS_ZOMBIE)
        return -1;

    *pid = child->desc.pid;
    *code = child->desc.exit_code;

    if (child->thread != 0) {
        if (sched_release_thread(child->thread) != 0)
            return -1;
        if (process_bind_thread(child, 0) != 0)
            return -1;
    }

    vm_space_free(&child->vm);
    return process_release(child);
}

static void notify_parent(struct process *p)
{
    struct process *parent = process_parent(p);

    if (parent == 0 || parent->desc.state == PROCESS_UNUSED ||
        parent->desc.state == PROCESS_ZOMBIE)
        return;
    (void)process_signal_send(parent, FORTUNA_SIGCHLD);
    if (parent->waiting_child)
        (void)sched_wake_process(parent);
}

static void sys_fork(struct trap_frame *frame)
{
    struct process *parent = process_current();
    struct process *child;
    struct thread *t;

    if (parent == 0 || !parent->vm.used) {
        frame->regs[9] = (u32)-1;
        return;
    }

    child = process_alloc();
    if (child == 0) {
        frame->regs[9] = (u32)-1;
        return;
    }

    /* F003.15：fork 继承父进程的进程组和会话，不另开会话。 */
    child->desc.pgid = parent->desc.pgid;
    child->desc.sid = parent->desc.sid;

    if (process_set_parent(child, parent) != 0 ||
        process_signal_inherit(child, parent) != 0 ||
        vm_space_clone(&child->vm, &parent->vm, child->desc.slot) != 0 ||
        process_set_state(child, PROCESS_READY) != 0) {
        vm_space_free(&child->vm);
        (void)process_release(child);
        frame->regs[9] = (u32)-1;
        return;
    }

    fd_table_clone(&child->fds, &parent->fds);
    t = thread_fork_user(frame, child,
                         parent->thread != 0 ? parent->thread->priority : 7);
    if (t == 0) {
        vm_space_free(&child->vm);
        (void)process_release(child);
        frame->regs[9] = (u32)-1;
        return;
    }

    frame->regs[9] = child->desc.pid;
}

static void sys_wait(struct trap_frame *frame)
{
    u32 pid = frame->regs[9];
    u32 code_ptr = frame->regs[10];
    u32 options = frame->regs[11];
    struct process *parent = process_current();
    struct process *child;
    u32 child_pid;
    u32 code;

    if (parent == 0 || !user_range_ok(code_ptr, sizeof(u32)) ||
        (options & ~(FORTUNA_WAIT_WUNTRACED | FORTUNA_WAIT_WCONTINUED)) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }

    for (;;) {
        child = process_wait_scan(parent, pid, options, 0);
        if (child == 0) {
            parent->waiting_child = 0;
            frame->regs[9] = (u32)-1;
            return;
        }
        if (child->desc.state == PROCESS_ZOMBIE) {
            parent->waiting_child = 0;
            if (child_reap(child, &child_pid, &code) != 0) {
                frame->regs[9] = (u32)-1;
                return;
            }
            *(volatile u32 *)code_ptr = code;
            process_signal_clear(parent, FORTUNA_SIGCHLD);
            frame->regs[9] = child_pid;
            return;
        }
        if (child->desc.continued != 0 &&
            (options & FORTUNA_WAIT_WCONTINUED) != 0) {
            parent->waiting_child = 0;
            child->desc.continued = 0;
            *(volatile u32 *)code_ptr = FORTUNA_WAIT_CONTINUED_CODE;
            frame->regs[9] = child->desc.pid;
            return;
        }
        if (child->desc.state == PROCESS_STOPPED && child->desc.stop_sig != 0 &&
            (options & FORTUNA_WAIT_WUNTRACED) != 0) {
            u32 sig = child->desc.stop_sig;

            parent->waiting_child = 0;
            child->desc.stop_sig = 0;
            *(volatile u32 *)code_ptr = FORTUNA_WAIT_STOP_CODE(sig);
            frame->regs[9] = child->desc.pid;
            return;
        }

        parent->waiting_child = 1;
        if (child->desc.state == PROCESS_ZOMBIE) {
            parent->waiting_child = 0;
            continue;
        }
        if (process_signal_interrupt_pending(parent) != 0) {
            parent->waiting_child = 0;
            frame->regs[9] = (u32)-3;
            return;
        }
        thread_sleep(1);
        parent->waiting_child = 0;
    }
}

static int kill_deliver(struct process *target, u32 sig, u32 self)
{
    u32 handler;

    if (sig == 0)
        return 1;
    if (process_signal_send(target, sig) != 0)
        return 0;
    handler = process_signal_handler(target, sig);
    if (target->desc.pid != self)
        (void)sched_wake_process(target);

    /*
     * F003.14/F003.27：SIGSTOP 立即冻结目标；默认动作的 SIGTSTP/TTIN/TTOU
     * 也走同一条路径。若只挂 pending，进程从 STOPPED 恢复后再次收到
     * SIGTSTP 时，睡眠系统调用会连续返回 -3，信号却可能赶不上在返回
     * 用户态前投递，作业会直接跑完退出。这里在发送点冻结，并清掉 pending，
     * 语义仍是“默认动作=停止”，自定义 handler / SIG_IGN 不受影响。
     */
    if (sig == FORTUNA_SIGSTOP ||
        (handler == FORTUNA_SIG_DFL &&
         (sig == FORTUNA_SIGTSTP || sig == FORTUNA_SIGTTIN ||
          sig == FORTUNA_SIGTTOU))) {
        (void)process_signal_clear(target, sig);
        return sched_stop_process(target) >= 0;
    }
    if (sig == FORTUNA_SIGCONT || sig == FORTUNA_SIGKILL)
        (void)sched_continue_process(target);
    return 1;
}

static void sys_kill(struct trap_frame *frame)
{
    struct process *sender = process_current();
    struct process *target;
    s32 pid = (s32)frame->regs[9];
    u32 sig = frame->regs[10];
    u32 pgid = 0;
    u32 self = 0;
    u32 hit = 0;
    u32 i;

    if (sender == 0 || sig > FORTUNA_SIG_MAX) {
        frame->regs[9] = (u32)-1;
        return;
    }
    self = sender->desc.pid;

    /*
     * F003.15：pid>0 单进程；pid==0 当前进程组；pid<0 指定进程组。
     * 没有 -1 表示“所有进程”的扩展语义，-1 只是组 1。
     */
    if (pid > 0) {
        target = process_find((u32)pid);
        if (target == 0 || !process_signal_can_send(sender, target) ||
            kill_deliver(target, sig, self) == 0) {
            frame->regs[9] = (u32)-1;
            return;
        }
        frame->regs[9] = 0;
        return;
    }

    pgid = pid == 0 ? sender->desc.pgid : (u32)(-pid);
    if (pgid == 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    for (i = 0; i < FORTUNA_MAX_PROCESSES; i++) {
        target = process_at(i);
        if (target == 0 || target->desc.pgid != pgid)
            continue;
        if (!process_signal_can_send_group(sender, target))
            continue;
        if (kill_deliver(target, sig, self) != 0)
            hit++;
    }
    frame->regs[9] = hit != 0 ? 0u : (u32)-1;
}

static void sys_sleep(struct trap_frame *frame)
{
    struct process *p = process_current();
    u32 ticks = frame->regs[9];

    if (ticks > 1000000u)
        ticks = 1000000u;
    if (process_signal_interrupt_pending(p) != 0) {
        frame->regs[9] = (u32)-3;
        return;
    }
    thread_sleep(ticks);
    frame->regs[9] = process_signal_interrupt_pending(p) != 0 ?
                     (u32)-3 : 0u;
}

static void sys_sigaction(struct trap_frame *frame)
{
    frame->regs[9] = (u32)process_sigaction(process_current(),
                                            frame->regs[9], frame->regs[10]);
}

static void sys_sigaction_flags(struct trap_frame *frame)
{
    frame->regs[9] = (u32)process_sigaction_flags(process_current(),
                                                 frame->regs[9],
                                                 frame->regs[10],
                                                 frame->regs[11]);
}

/*
 * F003.13：a0=base、a1=size、a2=oldp。base=size=0 关闭备用栈；
 * 否则必须是用户栈页内、16 B 对齐、至少 FORTUNA_SIG_ALT_MIN 的区间。
 * oldp 非空时写回旧的 base/size 两个 u32。
 */
static void sys_sigaltstack(struct trap_frame *frame)
{
    struct process *p = process_current();
    u32 base = frame->regs[9];
    u32 size = frame->regs[10];
    u32 oldp = frame->regs[11];
    u32 old_base = 0;
    u32 old_size = 0;

    if (p == 0 ||
        (oldp != 0 && !user_stack_range_ok(oldp, 2u * sizeof(u32)))) {
        frame->regs[9] = (u32)-1;
        return;
    }
    (void)process_signal_altstack_get(p, &old_base, &old_size);
    if (process_signal_altstack_set(p, base, size) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    if (oldp != 0) {
        ((volatile u32 *)oldp)[0] = old_base;
        ((volatile u32 *)oldp)[1] = old_size;
    }
    frame->regs[9] = 0;
}

static void sys_getpgid(struct trap_frame *frame)
{
    struct process *p;

    p = frame->regs[9] == 0 ? process_current() :
                              process_find(frame->regs[9]);
    if (p == 0 || (p != process_current() && process_parent(p) != process_current()))
        frame->regs[9] = (u32)-1;
    else
        frame->regs[9] = process_getpgid(p);
}

static void sys_setpgid(struct trap_frame *frame)
{
    struct process *self = process_current();
    struct process *p;
    u32 pgid;

    p = frame->regs[9] == 0 ? self : process_find(frame->regs[9]);
    if (self == 0 || p == 0 || (p != self && process_parent(p) != self)) {
        frame->regs[9] = (u32)-1;
        return;
    }
    pgid = frame->regs[10] != 0 ? frame->regs[10] : p->desc.pid;
    frame->regs[9] = (u32)process_setpgid(p, pgid);
}

static void sys_getsid(struct trap_frame *frame)
{
    struct process *p;

    p = frame->regs[9] == 0 ? process_current() :
                              process_find(frame->regs[9]);
    if (p == 0 || (p != process_current() && process_parent(p) != process_current()))
        frame->regs[9] = (u32)-1;
    else
        frame->regs[9] = process_getsid(p);
}

static void sys_setsid(struct trap_frame *frame)
{
    struct process *p = process_current();

    frame->regs[9] = p != 0 && process_setsid(p) == 0 ? p->desc.sid : (u32)-1;
}

static void sys_tcgetpgrp(struct trap_frame *frame)
{
    struct process *p = process_current();
    u32 fg;

    if (p == 0 || !current_fd_is_tty((int)frame->regs[9])) {
        frame->regs[9] = (u32)-1;
        return;
    }
    fg = tty_foreground_pgrp(p->desc.sid);
    frame->regs[9] = fg != 0 ? fg : (u32)-1;
}

static void sys_tcsetpgrp(struct trap_frame *frame)
{
    struct process *p = process_current();
    u32 pgid = frame->regs[10];
    u32 fg;
    u32 ttou_bit;

    if (p == 0 || !current_fd_is_tty((int)frame->regs[9])) {
        frame->regs[9] = (u32)-1;
        return;
    }
    fg = tty_foreground_pgrp(p->desc.sid);
    if (fg == 0 || pgid == 0 || !process_group_in_session(pgid, p->desc.sid)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    /*
     * F003.27：POSIX 作业控制要求后台调用者在未忽略、未屏蔽 SIGTTOU 时
     * 先收到 SIGTTOU。默认动作会把调用者停住，本次 tcsetpgrp 返回 -3；
     * shell 在启动时把 SIGTTOU 设为 SIG_IGN，才能在前台作业结束后收回
     * 控制终端。
     */
    ttou_bit = PROC_SIG_BIT(FORTUNA_SIGTTOU);
    if (p->desc.pgid != fg &&
        process_signal_handler(p, FORTUNA_SIGTTOU) != FORTUNA_SIG_IGN &&
        (process_signal_mask(p) & ttou_bit) == 0) {
        (void)process_signal_send(p, FORTUNA_SIGTTOU);
        frame->regs[9] = (u32)-3;
        return;
    }

    frame->regs[9] = tty_set_foreground(p->desc.sid, pgid) == 0 ? 0u : (u32)-1;
}

static void sys_ioctl(struct trap_frame *frame)
{
    struct process *p = process_current();
    int fd = (int)frame->regs[9];
    unsigned int request = frame->regs[10];
    u32 arg = frame->regs[11];
    u32 need = 0;

    if (p == 0 || !fd_is_tty(&p->fds, fd)) {
        frame->regs[9] = (u32)-1;
        return;
    }

    switch (request) {
    case TCGETS:
    case TCSETS:
    case TCSETSW:
    case TCSETSF:
        need = sizeof(struct termios);
        break;
    case TIOCGWINSZ:
    case TIOCSWINSZ:
        need = sizeof(struct winsize);
        break;
    case TIOCGPGRP:
    case TIOCSPGRP:
        need = sizeof(u32);
        break;
    case TIOCOUTQ:
        need = sizeof(int);
        break;
    case TIOCSTI:
        need = 1u;
        break;
    default:
        break;
    }
    if (need != 0 && (!user_range_ok(arg, need) ||
        (need >= 2u && (arg & 3u) != 0u))) {
        frame->regs[9] = (u32)-1;
        return;
    }

    frame->regs[9] = (u32)tty_ioctl(p, request, (void *)arg);
}

static void sys_sigreturn(struct trap_frame *frame)
{
    struct process *p = process_current();
    struct signal_frame *sf = (struct signal_frame *)frame->regs[9];
    u32 active_sig;
    u32 i;

    if (p == 0 || !process_signal_in_handler(p) ||
        ((u32)sf & 3u) != 0 ||
        !user_stack_range_ok((u32)sf, sizeof(*sf)) ||
        sf->magic != FORTUNA_SIGFRAME_MAGIC ||
        sf->sepc < VM_USER_CODE_BASE ||
        sf->sepc >= VM_USER_CODE_BASE + VM_USER_CODE_SIZE ||
        (sf->sepc & 1u) != 0 ||
        sf->regs[1] < VM_USER_STACK_BASE || sf->regs[1] > VM_USER_TOP ||
        (sf->restart_pc != 0 &&
         (sf->restart_pc < VM_USER_CODE_BASE ||
          sf->restart_pc >= VM_USER_CODE_BASE + VM_USER_CODE_SIZE ||
          (sf->restart_pc & 1u) != 0))) {
        frame->regs[9] = (u32)-1;
        return;
    }

    active_sig = p->sig.active_sig;
    if (process_signal_leave(p) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }

    for (i = 0; i < sizeof(frame->regs) / sizeof(frame->regs[0]); i++)
        frame->regs[i] = sf->regs[i];
    frame->sepc = sf->sepc;
    frame->sstatus = SSTATUS_SPIE | SSTATUS_SUM;

    /*
     * F003.12：只有当前 handler 的信号注册了 SA_RESTART，才回到 ecall
     * 重执行；原始 a0 在 trap_handler 进入系统调用前保存。
     */
    if (sf->restart_pc != 0 &&
        (process_signal_flags(p, active_sig) & FORTUNA_SA_RESTART) != 0) {
        frame->sepc = sf->restart_pc;
        frame->regs[9] = sf->restart_a0;
    }
    process_syscall_restart_clear(p);
}

static void sys_sigprocmask(struct trap_frame *frame)
{
    struct process *p = process_current();
    u32 how = frame->regs[9];
    u32 mask = frame->regs[10];
    u32 oldp = frame->regs[11];
    u32 old;

    if (p == 0 || how > FORTUNA_SIG_SETMASK ||
        (oldp != 0 && !user_stack_range_ok(oldp, sizeof(u32)))) {
        frame->regs[9] = (u32)-1;
        return;
    }
    old = process_signal_mask(p);
    if (process_signal_mask_set(p, how, mask) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    if (oldp != 0)
        *(volatile u32 *)oldp = old;
    frame->regs[9] = 0;
}

/*
 * F003.9：只返回“被屏蔽且 pending”的集合，不消费信号。输出指针必须在
 * 用户栈上，因为代码页是 RX。
 */
static void sys_sigpending(struct trap_frame *frame)
{
    struct process *p = process_current();
    u32 setp = frame->regs[9];

    if (p == 0 || setp == 0 || !user_stack_range_ok(setp, sizeof(u32))) {
        frame->regs[9] = (u32)-1;
        return;
    }
    *(volatile u32 *)setp = process_signal_pending(p) &
                             process_signal_mask(p);
    frame->regs[9] = 0;
}

/*
 * F003.8：sigsuspend 只等“会被投递”的信号。SIG_IGN 和默认忽略的 SIGCHLD
 * 先清掉再继续睡，避免它们把等待立刻打断，也避免 pending 位留下空转。
 */
static int signal_wakeup_pending(struct process *p)
{
    u32 pending = process_signal_pending(p) & ~process_signal_mask(p);
    u32 sig;
    int wake = 0;

    for (sig = 1; sig <= FORTUNA_SIG_MAX; sig++) {
        u32 bit = PROC_SIG_BIT(sig);
        u32 handler;

        if ((pending & bit) == 0)
            continue;
        handler = process_signal_handler(p, sig);
        if ((sig == FORTUNA_SIGCHLD &&
             (handler == FORTUNA_SIG_DFL || handler == FORTUNA_SIG_IGN)) ||
            (sig != FORTUNA_SIGKILL && handler == FORTUNA_SIG_IGN)) {
            (void)process_signal_clear(p, sig);
            pending &= ~bit;
            continue;
        }
        wake = 1;
    }
    return wake;
}

/*
 * F003.10：等待并取走 set 里最低的 blocked pending 信号。set 必须已经被
 * 当前屏蔽字覆盖，避免偷走本该投递到 handler 的未屏蔽信号。返回 0 并把
 * 信号号写到用户栈；其他可投递信号先返回 -1，让统一投递路径处理。
 */
static void sys_sigwait(struct trap_frame *frame)
{
    struct process *p = process_current();
    u32 set = frame->regs[9];
    u32 outp = frame->regs[10];
    u32 sig;

    if (p == 0 || set == 0 || (set & ~process_signal_mask(p)) != 0 ||
        outp == 0 || !user_stack_range_ok(outp, sizeof(u32))) {
        frame->regs[9] = (u32)-1;
        return;
    }

    for (;;) {
        sig = process_signal_take(p, set);
        if (sig != 0)
            break;
        if (signal_wakeup_pending(p)) {
            frame->regs[9] = (u32)-1;
            return;
        }
        thread_sleep(1);
    }

    *(volatile u32 *)outp = sig;
    frame->regs[9] = 0;
}

static void sys_sigsuspend(struct trap_frame *frame)
{
    struct process *p = process_current();
    u32 mask = frame->regs[9];
    u32 old;

    if (p == 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    old = process_signal_mask(p);
    if (process_signal_mask_set(p, FORTUNA_SIG_SETMASK, mask) != 0) {
        frame->regs[9] = (u32)-1;
        return;
    }
    while (!signal_wakeup_pending(p))
        thread_sleep(1);
    (void)process_signal_mask_set(p, FORTUNA_SIG_SETMASK, old);
    frame->regs[9] = (u32)-1;
}

static void sys_exit(struct trap_frame *frame)
{
    struct process *p = process_current();

    if (p != 0) {
        (void)process_set_exit_code(p, frame->regs[9]);
        (void)process_reparent_orphans(p);
        notify_parent(p);
        fd_table_close_all(&p->fds);
    }
    sched_exit_current();
}

static void sys_bt_connect(struct trap_frame *frame)
{
    u32 ptr = frame->regs[9];
    u8 addr[BT_ADDR_LEN];

    if (!user_range_ok(ptr, BT_ADDR_LEN)) {
        frame->regs[9] = (u32)-1;
        return;
    }
    for (u32 i = 0; i < BT_ADDR_LEN; i++)
        addr[i] = ((volatile u8 *)ptr)[i];
    frame->regs[9] = (u32)bt_connect(addr);
}

static void sys_bt_disconnect(struct trap_frame *frame)
{
    frame->regs[9] = (u32)bt_disconnect();
}

static void sys_bt_state(struct trap_frame *frame)
{
    frame->regs[9] = bt_state();
}

static void sys_bt_audio(struct trap_frame *frame)
{
    frame->regs[9] = (u32)bt_audio_mode((int)frame->regs[9]);
}

static void sys_bt_audio_state(struct trap_frame *frame)
{
    frame->regs[9] = (u32)bt_audio_state();
}

static void sys_notify(struct trap_frame *frame)
{
    u32 ptr = frame->regs[9];
    u32 len = frame->regs[10];
    u8 buf[64];

    if (len > sizeof(buf))
        len = sizeof(buf);
    if (ptr != 0) {
        if (!user_range_ok(ptr, len)) {
            frame->regs[9] = (u32)-1;
            return;
        }
        for (u32 i = 0; i < len; i++)
            buf[i] = ((volatile u8 *)ptr)[i];
    }
    frame->regs[9] = (u32)net_notify((const char *)buf, len);
}

void syscall_dispatch(struct trap_frame *frame)
{
    u32 number = frame->regs[16]; /* a7 = x17 */

    switch (number) {
    case SYS_WRITE:
        sys_write(frame);
        break;
    case SYS_EXIT:
        sys_exit(frame);
        break;
    case SYS_READ:
        sys_read(frame);
        break;
    case SYS_OPEN:
        sys_open(frame);
        break;
    case SYS_CLOSE:
        sys_close(frame);
        break;
    case SYS_FD_READ:
        sys_fd_read(frame);
        break;
    case SYS_FD_WRITE:
        sys_fd_write(frame);
        break;
    case SYS_FD_SEEK:
        sys_fd_seek(frame);
        break;
    case SYS_GETPID:
        sys_getpid(frame);
        break;
    case SYS_THREAD_PID:
        sys_thread_pid(frame);
        break;
    case SYS_PROC_STATE:
        sys_proc_state(frame);
        break;
    case SYS_PROC_BLOCKS:
        sys_proc_blocks(frame);
        break;
    case SYS_FORK:
        sys_fork(frame);
        break;
    case SYS_WAIT:
        sys_wait(frame);
        break;
    case SYS_PIPE:
        sys_pipe(frame);
        break;
    case SYS_DUP:
        sys_dup(frame);
        break;
    case SYS_DUP2:
        sys_dup2(frame);
        break;
    case SYS_PIPE_COUNT:
        frame->regs[9] = pipe_live_count();
        break;
    case SYS_KILL:
        sys_kill(frame);
        break;
    case SYS_SIG_PENDING:
        frame->regs[9] = process_current() != 0 ?
                         process_signal_pending(process_current()) : 0;
        break;
    case SYS_SIG_LAST:
        frame->regs[9] = process_current() != 0 ?
                         process_signal_last(process_current()) : 0;
        break;
    case SYS_SLEEP:
        sys_sleep(frame);
        break;
    case SYS_PROC_PPID:
        frame->regs[9] = process_parent_pid(
            process_find(sched_thread_pid(frame->regs[9])));
        break;
    case SYS_SIGACTION:
        sys_sigaction(frame);
        break;
    case SYS_SIGACTION_FLAGS:
        sys_sigaction_flags(frame);
        break;
    case SYS_SIGALTSTACK:
        sys_sigaltstack(frame);
        break;
    case SYS_GETPGID:
        sys_getpgid(frame);
        break;
    case SYS_SETPGID:
        sys_setpgid(frame);
        break;
    case SYS_GETSID:
        sys_getsid(frame);
        break;
    case SYS_SETSID:
        sys_setsid(frame);
        break;
    case SYS_TCGETPGRP:
        sys_tcgetpgrp(frame);
        break;
    case SYS_TCSETPGRP:
        sys_tcsetpgrp(frame);
        break;
    case SYS_IOCTL:
        sys_ioctl(frame);
        break;
    case SYS_BT_CONNECT:
        sys_bt_connect(frame);
        break;
    case SYS_BT_DISCONNECT:
        sys_bt_disconnect(frame);
        break;
    case SYS_BT_STATE:
        sys_bt_state(frame);
        break;
    case SYS_NOTIFY:
        sys_notify(frame);
        break;
    case SYS_BT_AUDIO:
        sys_bt_audio(frame);
        break;
    case SYS_BT_AUDIO_STATE:
        sys_bt_audio_state(frame);
        break;
    case SYS_SCHED_WAIT_STATS:
        sys_sched_wait_stats(frame);
        break;
    case SYS_GETPRIORITY:
        sys_getpriority(frame);
        break;
    case SYS_SETPRIORITY:
        sys_setpriority(frame);
        break;
    case SYS_PROC_CPU_TICKS:
        sys_proc_cpu_ticks(frame);
        break;
    case SYS_SCHED_STATS:
        sys_sched_stats(frame);
        break;
    case SYS_SIGRETURN:
        sys_sigreturn(frame);
        break;
    case SYS_SIGPROCMASK:
        sys_sigprocmask(frame);
        break;
    case SYS_SIGSUSPEND:
        sys_sigsuspend(frame);
        break;
    case SYS_SIGPENDING:
        sys_sigpending(frame);
        break;
    case SYS_SIGWAIT:
        sys_sigwait(frame);
        break;
    case SYS_VFS_COUNT:
        frame->regs[9] = vfs_capacity();
        break;
    case SYS_VFS_INFO:
        sys_vfs_info(frame);
        break;
    case SYS_VFS_OPEN:
        sys_vfs_open(frame);
        break;
    case SYS_VFS_READ:
        sys_vfs_read(frame);
        break;
    case SYS_VFS_WRITE:
        sys_vfs_write(frame);
        break;
    case SYS_BLOCK_STAT:
        sys_block_stat(frame);
        break;
    case SYS_VFS_CREATE:
        sys_vfs_create(frame);
        break;
    case SYS_VFS_APPEND:
        sys_vfs_append(frame);
        break;
    case SYS_VFS_TRUNCATE:
        sys_vfs_truncate(frame);
        break;
    case SYS_VFS_REMOVE:
        sys_vfs_remove(frame);
        break;
    case SYS_VFS_RENAME:
        sys_vfs_rename(frame);
        break;
    case SYS_TICKS:
        frame->regs[9] = sched_ticks();
        break;
    case SYS_THREAD_COUNT:
        frame->regs[9] = sched_thread_capacity();
        break;
    case SYS_THREAD_STAT:
        sys_thread_stat(frame);
        break;
    case SYS_EXEC:
        sys_exec(frame);
        break;
    default:
        frame->regs[9] = (u32)-1;
        break;
    }
}
