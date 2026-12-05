#include "trap.h"

#include "drivers/plic.h"
#include "drivers/uart.h"
#include "process.h"
#include "rt_platform.h"
#include "sbi.h"
#include "sched.h"
#include "syscall.h"
#include "types.h"
#include "vm.h"

#define SCAUSE_INTERRUPT 0x80000000u
#define SCAUSE_CODE_MASK 0x7fffffffu
#define IRQ_S_SOFTWARE 1u
#define IRQ_S_TIMER 5u
#define IRQ_S_EXTERNAL 9u

#define SIE_SSIE (1u << 1)
#define SIE_STIE (1u << 5)
#define SIE_SEIE (1u << 9)
#define SSTATUS_SIE (1u << 1)
#define SSTATUS_SPIE (1u << 5)
#define SSTATUS_SPP (1u << 8)
#define SSTATUS_SUM (1u << 18)
#define SIP_SSIP (1u << 1)

#define SCAUSE_INST_PAGE_FAULT 12u
#define SCAUSE_LOAD_PAGE_FAULT 13u
#define SCAUSE_STORE_PAGE_FAULT 15u

#define TIMER_INTERVAL 100000u /* QEMU virt 10 MHz timebase，10 ms */

extern void trap_entry(void);

#ifdef FORTUNA_RENODE
/*
 * Renode 的 RiscV32 不实现 S-mode timer 的 STIP 注入，M-mode 垫片改用
 * SSIP 转发节拍。只有从未收到过真正的 S-timer 中断时才用 SSIP 当 tick，
 * QEMU 下不受影响。
 */
static int timer_irq_seen;

int timer_irq_present(void)
{
    return timer_irq_seen;
}
#endif

static void panic_code(const char *message, u32 scause, u32 sepc,
                       struct trap_frame *frame)
{
    u32 sp;
    u32 satp;
    u32 stval;
    struct process *p = process_current();

    __asm__ volatile("mv %0, sp" : "=r"(sp));
    __asm__ volatile("csrr %0, satp" : "=r"(satp));
    __asm__ volatile("csrr %0, stval" : "=r"(stval));
    uart_puts("Fortuna panic: ");
    uart_puts(message);
    uart_puts(" scause=");
    uart_put_u32(scause);
    uart_puts(" sepc=");
    uart_put_u32(sepc);
    uart_puts(" stval=");
    uart_put_u32(stval);
    uart_puts(" sp=");
    uart_put_u32(sp);
    uart_puts(" satp=");
    uart_put_u32(satp);
    uart_puts(" pid=");
    uart_put_u32(p != 0 ? p->desc.pid : 0);
    uart_puts(" tid=");
    uart_put_u32(sched_current_index());
    uart_puts(" orig_sp=");
    uart_put_u32(frame != 0 ? frame->regs[1] : 0);
    uart_puts(" sstatus=");
    uart_put_u32(frame != 0 ? frame->sstatus : 0);
    uart_puts("\n");
    for (;;)
        __asm__ volatile("wfi");
}

void trap_init(void)
{
    __asm__ volatile("csrw stvec, %0" : : "r"(trap_entry));
    __asm__ volatile("csrw sscratch, zero");
}

void timer_start(void)
{
    sbi_set_timer(rdtime() + TIMER_INTERVAL);

    __asm__ volatile("csrs sie, %0"
                     :
                     : "r"(SIE_SSIE | SIE_STIE | SIE_SEIE)
                     : "memory");
    __asm__ volatile("csrs sstatus, %0"
                     :
                     : "r"(SSTATUS_SIE)
                     : "memory");
}

static int deliver_handler(struct trap_frame *frame, struct process *p,
                           u32 sig, u32 handler)
{
    struct signal_frame *sf;
    u32 sp = frame->regs[1];
    u32 ssp;
    u32 flags = process_signal_flags(p, sig);
    u32 alt_base = 0;
    u32 alt_size = 0;
    u32 restart_pc = 0;
    u32 restart_a0 = 0;
    u32 i;
    int on_alt = 0;

    /*
     * F003.13：SA_ONSTACK 且配置了合法备用栈时，把信号帧放到备用栈顶；
     * 备用栈不可用时退回当前用户栈，不改变 handler ABI。
     */
    if ((flags & FORTUNA_SA_ONSTACK) != 0) {
        (void)process_signal_altstack_get(p, &alt_base, &alt_size);
        if (alt_size >= sizeof(*sf) && alt_base >= VM_USER_STACK_BASE &&
            alt_base + alt_size <= VM_USER_TOP) {
            on_alt = 1;
            sp = alt_base + alt_size;
        }
    }
    if (sp < VM_USER_STACK_BASE + sizeof(*sf) || sp > VM_USER_TOP)
        return -1;
    ssp = (sp - (u32)sizeof(*sf)) & ~15u;
    if (ssp < (on_alt != 0 ? alt_base : VM_USER_STACK_BASE))
        return -1;
    if (process_signal_enter_alt(p, sig, on_alt) != 0)
        return -1;

    sf = (struct signal_frame *)ssp;
    sf->magic = FORTUNA_SIGFRAME_MAGIC;
    for (i = 0; i < sizeof(frame->regs) / sizeof(frame->regs[0]); i++)
        sf->regs[i] = frame->regs[i];
    sf->sepc = frame->sepc;
    sf->sstatus = frame->sstatus;
    sf->flags = flags;
    (void)process_syscall_restart_take(p, &restart_pc, &restart_a0);
    sf->restart_pc = restart_pc;
    sf->restart_a0 = restart_a0;

    frame->regs[0] = 0;
    frame->regs[1] = ssp;
    frame->regs[9] = sig;
    frame->regs[10] = ssp;
    frame->sepc = handler;
    frame->sstatus = SSTATUS_SPIE | SSTATUS_SUM;
    return 0;
}

static void terminate_process(struct process *p, u32 sig)
{
    struct process *parent;

    if (p == 0)
        return;
    parent = process_parent(p);
    (void)process_set_exit_code(p, PROC_EXIT_STATUS(sig));
    (void)process_reparent_orphans(p);
    fd_table_close_all(&p->fds);
    if (parent != 0 &&
        process_signal_send(parent, FORTUNA_SIGCHLD) == 0 &&
        parent->waiting_child)
        (void)sched_wake_process(parent);
    sched_exit_current();
}

static void deliver_signals(struct trap_frame *frame)
{
    struct process *p = process_current();

    if (p == 0 || p->desc.state == PROCESS_ZOMBIE)
        return;
    for (;;) {
        u32 handler;
        u32 pending = process_signal_pending(p);
        u32 sig = ((pending & (PROC_SIG_BIT(FORTUNA_SIGKILL))) != 0) ?
                  FORTUNA_SIGKILL : process_signal_peek_unblocked(p);

        if (sig == 0)
            return;
        if (p->sig.in_handler && sig != FORTUNA_SIGKILL)
            return;
        handler = process_signal_handler(p, sig);
        if (sig == FORTUNA_SIGKILL)
            (void)process_signal_clear(p, sig);
        else
            (void)process_signal_next(p);
        if (sig == FORTUNA_SIGCHLD &&
            (handler == FORTUNA_SIG_DFL || handler == FORTUNA_SIG_IGN))
            continue;
        if (sig == FORTUNA_SIGSTOP) {
            (void)sched_stop_process(p);
            return;
        }
        if (sig == FORTUNA_SIGCONT) {
            (void)sched_continue_process(p);
            if (handler == FORTUNA_SIG_DFL || handler == FORTUNA_SIG_IGN)
                continue;
        }
        if (handler == FORTUNA_SIG_IGN && sig != FORTUNA_SIGKILL)
            continue;
        /* SIGWINCH 的默认动作是忽略，不是终止。 */
        if (handler == FORTUNA_SIG_DFL && sig == FORTUNA_SIGWINCH)
            continue;
        /*
         * F003.25：SIGTSTP/SIGTTIN/SIGTTOU 的默认动作是停止，
         * 不是终止；SIG_IGN 已在上面跳过，handler 走正常用户栈。
         */
        if (handler == FORTUNA_SIG_DFL &&
            (sig == FORTUNA_SIGTSTP || sig == FORTUNA_SIGTTIN ||
             sig == FORTUNA_SIGTTOU)) {
            (void)sched_stop_process(p);
            return;
        }
        if (handler != FORTUNA_SIG_DFL && sig != FORTUNA_SIGKILL &&
            deliver_handler(frame, p, sig, handler) == 0)
            return;

        terminate_process(p, sig);
        return;
    }
}

static void handle_user_page_fault(struct trap_frame *frame, u32 code, u32 scause)
{
    struct process *p = process_current();
    u32 bit = PROC_SIG_BIT(FORTUNA_SIGSEGV);
    u32 stval;

    __asm__ volatile("csrr %0, stval" : "=r"(stval));

    /*
     * 虚拟内存兑现：地址在许下的区间内就取一片、补页表，sepc 不动，
     * 返回后这条指令重新执行。命中不算故障，只有落空才是 SIGSEGV。
     */
    if (p != 0 && p->desc.state != PROCESS_ZOMBIE &&
        vm_fault(&p->vm, stval, scause == SCAUSE_STORE_PAGE_FAULT) == 0) {
        static u32 committed_prints;

        if (committed_prints < 4u) {
            committed_prints++;
            uart_puts("vm: shard ");
            uart_put_u32(vm_frame_used());
            uart_puts("/");
            uart_put_u32(vm_frame_total());
            uart_puts(" at 0x");
            uart_put_hex(stval);
            uart_puts("\n");
        }
        return;
    }

    uart_puts("Fortuna user page fault: scause=");
    uart_put_u32(scause);
    uart_puts(" code=");
    uart_put_u32(code);
    uart_puts(" stval=");
    uart_put_u32(stval);
    uart_puts(" sepc=");
    uart_put_u32(frame->sepc);
    uart_puts(" pid=");
    uart_put_u32(p != 0 ? p->desc.pid : 0);
    uart_puts(" tid=");
    uart_put_u32(sched_current_index());
    uart_puts("\n");

    if (p == 0 || p->desc.state == PROCESS_ZOMBIE) {
        panic_code("user page fault without process", scause, frame->sepc,
                   frame);
    }

    /*
     * 页错误不能像普通信号那样延迟：handler 里再 fault、信号被屏蔽，
     * 或用户把 SIGSEGV 设成 SIG_IGN，都会让故障指令反复重入。
     * 这几种情况直接按默认动作终止。
     */
    if (process_signal_in_handler(p) ||
        (process_signal_mask(p) & bit) != 0 ||
        process_signal_handler(p, FORTUNA_SIGSEGV) == FORTUNA_SIG_IGN) {
        terminate_process(p, FORTUNA_SIGSEGV);
        return;
    }

    if (process_signal_send(p, FORTUNA_SIGSEGV) != 0)
        terminate_process(p, FORTUNA_SIGSEGV);
}

struct trap_frame *trap_handler(struct trap_frame *frame)
{
    u32 scause;

    __asm__ volatile("csrr %0, scause" : "=r"(scause));

    if ((scause & SCAUSE_INTERRUPT) != 0) {
        u32 code = scause & SCAUSE_CODE_MASK;

        if (code == IRQ_S_TIMER) {
#ifdef FORTUNA_RENODE
            timer_irq_seen = 1;
#endif
            rt_platform_tick_stamp();
            sched_tick();
            sbi_set_timer(rdtime() + TIMER_INTERVAL);
        } else if (code == IRQ_S_SOFTWARE) {
            __asm__ volatile("csrc sip, %0" : : "r"(SIP_SSIP) : "memory");
#ifdef FORTUNA_RENODE
            if (!timer_irq_seen) {
                rt_platform_tick_stamp();
                sched_tick();
            }
#endif
            sched_mark_resched();
        } else if (code == IRQ_S_EXTERNAL) {
            plic_handle();
        } else {
            panic_code("unexpected interrupt", scause, frame->sepc, frame);
        }
    } else {
        u32 code = scause & SCAUSE_CODE_MASK;

        if (code == 8u) { /* ecall from U-mode */
            /*
             * F003.25：SIGKILL 不能在系统调用里排队。进程从 STOPPED
             * 恢复后可能立刻调用 exit，如果先执行 exit 再投递，死亡
             * 信号会输给退出码。进入 ecall 时先处理待决 SIGKILL。
             */
            if ((process_signal_pending(process_current()) &
                 (PROC_SIG_BIT(FORTUNA_SIGKILL))) != 0) {
                deliver_signals(frame);
                return sched_on_trap(frame);
            }
            frame->sepc += 4u;
            frame->pad[0] = frame->regs[9];
            syscall_dispatch(frame);
            if ((s32)frame->regs[9] == -3)
                process_syscall_restart_record(process_current(),
                                               frame->sepc - 4u,
                                               frame->pad[0]);
        } else if (code == SCAUSE_INST_PAGE_FAULT ||
                   code == SCAUSE_LOAD_PAGE_FAULT ||
                   code == SCAUSE_STORE_PAGE_FAULT) {
            if ((frame->sstatus & SSTATUS_SPP) != 0) {
                /*
                 * 内核态进程也会读自己的分片机：许诺区里的访问先兑一片，
                 * 落空才算内核故障。取指错误不兑现，那只能是页表本身坏了。
                 */
                struct process *kp = process_current();
                u32 kva;

                __asm__ volatile("csrr %0, stval" : "=r"(kva));
                if (code != SCAUSE_INST_PAGE_FAULT && kp != 0 &&
                    kp->vm.used &&
                    vm_fault(&kp->vm, kva,
                             code == SCAUSE_STORE_PAGE_FAULT) == 0) {
                    static u32 kernel_shard_prints;

                    if (kernel_shard_prints < 2u) {
                        kernel_shard_prints++;
                        uart_puts("vm: shard ");
                        uart_put_u32(vm_frame_used());
                        uart_puts("/");
                        uart_put_u32(vm_frame_total());
                        uart_puts(" at 0x");
                        uart_put_hex(kva);
                        uart_puts(" kernel\n");
                    }
                    return sched_on_trap(frame);
                }
                panic_code("kernel page fault", scause, frame->sepc, frame);
            }
            handle_user_page_fault(frame, code, scause);
        } else {
            panic_code("unexpected exception", scause, frame->sepc, frame);
        }
    }

    if ((frame->sstatus & 0x100u) == 0)
        deliver_signals(frame);

    return sched_on_trap(frame);
}
