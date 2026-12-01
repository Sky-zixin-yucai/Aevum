#include "trap.h"

#include "drivers/plic.h"
#include "drivers/uart.h"
#include "process.h"
#include "sbi.h"
#include "sched.h"
#include "syscall.h"
#include "types.h"

#define SCAUSE_INTERRUPT 0x80000000u
#define SCAUSE_CODE_MASK 0x7fffffffu
#define IRQ_S_SOFTWARE 1u
#define IRQ_S_TIMER 5u
#define IRQ_S_EXTERNAL 9u

#define SIE_SSIE (1u << 1)
#define SIE_STIE (1u << 5)
#define SIE_SEIE (1u << 9)
#define SSTATUS_SIE (1u << 1)
#define SIP_SSIP (1u << 1)

#define TIMER_INTERVAL 100000u /* QEMU virt 10 MHz timebase，10 ms */

extern void trap_entry(void);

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
    uart_put_u32(p != 0 ? p->pid : 0);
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

static void deliver_signals(void)
{
    struct process *p = process_current();
    u32 sig;

    if (p == 0 || p->state == PROCESS_ZOMBIE)
        return;
    while ((sig = process_signal_next(p)) != 0) {
        struct process *parent = p->parent;

        if (sig == FORTUNA_SIGCHLD)
            continue;
        (void)process_set_exit_code(p, 0x80000000u | sig);
        (void)process_reparent_orphans(p);
        fd_table_close_all(&p->fds);
        if (parent != 0 &&
            process_signal_send(parent, FORTUNA_SIGCHLD) == 0 &&
            parent->waiting_child)
            (void)sched_wake_process(parent);
        sched_exit_current();
        return;
    }
}

struct trap_frame *trap_handler(struct trap_frame *frame)
{
    u32 scause;

    __asm__ volatile("csrr %0, scause" : "=r"(scause));

    if ((scause & SCAUSE_INTERRUPT) != 0) {
        u32 code = scause & SCAUSE_CODE_MASK;

        if (code == IRQ_S_TIMER) {
            sched_tick();
            sbi_set_timer(rdtime() + TIMER_INTERVAL);
        } else if (code == IRQ_S_SOFTWARE) {
            __asm__ volatile("csrc sip, %0" : : "r"(SIP_SSIP) : "memory");
            sched_mark_resched();
        } else if (code == IRQ_S_EXTERNAL) {
            plic_handle();
        } else {
            panic_code("unexpected interrupt", scause, frame->sepc, frame);
        }
    } else {
        u32 code = scause & SCAUSE_CODE_MASK;

        if (code == 8u) { /* ecall from U-mode */
            frame->sepc += 4u;
            syscall_dispatch(frame);
        } else {
            panic_code("unexpected exception", scause, frame->sepc, frame);
        }
    }

    if ((frame->sstatus & 0x100u) == 0)
        deliver_signals();

    return sched_on_trap(frame);
}
