#ifndef FORTUNA_TINY_PROCESS_H
#define FORTUNA_TINY_PROCESS_H

#include "task.h"
#include "trap.h"
#include "types.h"

#include "signal.h"
#include "table.h"

#define TINY_PROC_MAX 12u
#define TINY_PID_NONE 0u
#define TINY_PID_INIT 1u
#define TINY_FD_MAX 8u

/* 信号号只有一份来源：common/proc。这里保留 Tiny 的历史名字。 */
#define TINY_SIG_MAX PROC_SIG_MAX
#define TINY_SIGKILL PROC_SIGKILL
#define TINY_SIGTERM PROC_SIGTERM
#define TINY_SIGCHLD PROC_SIGCHLD
#define TINY_SIGCONT PROC_SIGCONT

#define TINY_FD_UNUSED 0u
#define TINY_FD_CONSOLE 1u
#define TINY_FD_PIPE_READ 2u
#define TINY_FD_PIPE_WRITE 3u

#define TINY_PROC_STACK_SIZE 1024u
#define TINY_PIPE_BYTES 256u

/* 状态取值来自共享状态机；SLEEPING 只是 App 侧 BLOCKED 的别名。 */
enum tiny_proc_state {
    TINY_PROC_UNUSED = PROC_STATE_UNUSED,
    TINY_PROC_NEW = PROC_STATE_NEW,
    TINY_PROC_READY = PROC_STATE_READY,
    TINY_PROC_RUNNING = PROC_STATE_RUNNING,
    TINY_PROC_SLEEPING = PROC_STATE_BLOCKED,
    TINY_PROC_ZOMBIE = PROC_STATE_ZOMBIE,
    TINY_PROC_STOPPED = PROC_STATE_STOPPED
};

struct tiny_fd {
    uint8_t kind;
    uint8_t flags;
    int16_t pipe;
};

/*
 * desc/sig 必须是共享层的那些类型且 desc 在首位：身份、父子、信号位图
 * 与进程表只有一份实现。Tiny 只补自己的载荷：静态栈、任务绑定、console fd。
 */
struct tiny_process {
    struct proc_desc desc;
    struct proc_sig sig;
    int8_t task_id;
    uint8_t fd_count;
    struct tiny_fd fds[TINY_FD_MAX];
    void *stack;
    size_t stack_size;
    trap_frame_t saved_frame;
};

#define TINY_SYS_YIELD 0u
#define TINY_SYS_FORK 1u
#define TINY_SYS_EXIT 2u
#define TINY_SYS_SIGRETURN 3u
#define TINY_SYS_GETPID 4u
#define TINY_SYS_EXEC 5u

/* 进程层只做描述符、身份、fd 与信号；上下文切换仍由 task/sched 负责。 */
void process_system_init(void);

int process_create(const char *name, task_entry_t entry, void *arg,
                   uint8_t priority, void *stack, size_t stack_size,
                   uint32_t parent_pid);
int process_release(uint32_t pid);
struct tiny_process *process_find(uint32_t pid);
struct tiny_process *process_current(void);
uint32_t process_current_pid(void);

/* fork 从 ecall 帧克隆当前任务：父返回子 pid，子返回 0。 */
trap_frame_t *process_fork_frame(trap_frame_t *frame);
int process_mark_exit(uint32_t code);
int process_exit_current(uint32_t code);
trap_frame_t *process_sigreturn_frame(trap_frame_t *frame);
trap_frame_t *process_exec_frame(trap_frame_t *frame, void (*entry)(void *),
                                 void *arg);
int process_wait(uint32_t pid, uint32_t *exit_code);

int process_kill(uint32_t pid, uint32_t sig);
int process_setpgid(uint32_t pid, uint32_t pgid);
uint32_t process_getpgid(uint32_t pid);
uint32_t process_getsid(uint32_t pid);
int process_signal_pending(uint32_t pid);
int process_sigmask(uint32_t pid, uint32_t mask);
int process_sigaction(uint32_t pid, uint32_t sig, uint32_t handler);
int process_check_signals(trap_frame_t *frame);

int process_fd_open_console(uint32_t pid);
int process_fd_close(uint32_t pid, int fd);
int process_fd_write(uint32_t pid, int fd, const char *data, size_t len);

/* 任务侧系统调用包装；M-mode ecall 由 trap.c 按 a7 分发。 */
int tiny_fork(void);
int tiny_getpid(void);
void tiny_exit(int code);
int tiny_exec(void (*entry)(void *), void *arg);

#endif
