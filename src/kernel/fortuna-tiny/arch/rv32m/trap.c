#include "trap.h"
#include "board.h"
#include "process.h"
#include "rt_platform.h"
#include "task.h"
#include "timebase.h"

#define MCAUSE_INTERRUPT (1u << 31)
#define TIMER_CPU_INTERRUPT 1u

static inline void write_mtvec(uintptr_t value)
{
    __asm__ volatile("csrw mtvec, %0" : : "r"(value));
}

void trap_init(void)
{
    extern void trap_entry(void);

    write_mtvec((uintptr_t)trap_entry);
}

trap_frame_t *trap_handler(trap_frame_t *frame)
{
    sched_note_frame(frame);

    if ((frame->mcause & MCAUSE_INTERRUPT) != 0) {
        uint32_t code = frame->mcause & 0x1Fu;

        if (code == TIMER_CPU_INTERRUPT) {
            trap_frame_t *next;

            rt_platform_tick_stamp();
            timebase_ack_tick();
            next = sched_tick_frame();
            if (next != NULL) {
                (void)process_check_signals(next);
                return next;
            }
            uart_puts("\n[fortuna-tiny] tick with no runnable task\n");
            for (;;)
                __asm__ volatile("wfi");
        }

        uart_puts("\n[fortuna-tiny] unexpected irq=");
        uart_put_hex(code);
        uart_puts("\n");
        for (;;)
            __asm__ volatile("wfi");
    }

    /*
     * M-mode ecall carries the syscall number in a7.  YIELD keeps the
     * cooperative semantics; FORK/EXIT/SIGRETURN are the process ABI.
     */
    if (frame->mcause == 11u) {
        trap_frame_t *next;

        switch (frame->x17) {
        case TINY_SYS_FORK:
            next = process_fork_frame(frame);
            (void)process_check_signals(next);
            return next;
        case TINY_SYS_EXIT:
            (void)process_mark_exit(frame->x10);
            next = sched_yield_frame();
            if (next != NULL)
                return next;
            break;
        case TINY_SYS_SIGRETURN:
            next = process_sigreturn_frame(frame);
            (void)process_check_signals(next);
            return next;
        case TINY_SYS_EXEC: {
            uint32_t entry = frame->x10;
            uint32_t arg = frame->x11;

            next = process_exec_frame(frame, (void (*)(void *))(uintptr_t)entry,
                                      (void *)(uintptr_t)arg);
            return next;
        }
        case TINY_SYS_GETPID:
            frame->x10 = process_current_pid();
            frame->mepc += 4u;
            (void)process_check_signals(frame);
            return frame;
        case TINY_SYS_YIELD:
        default:
            next = sched_yield_frame();
            if (next != NULL) {
                (void)process_check_signals(next);
                return next;
            }
            break;
        }

        uart_puts("\n[fortuna-tiny] yield with no runnable task\n");
        for (;;) {
            __asm__ volatile("wfi");
        }
    }

    uart_puts("\n[fortuna-tiny] trap\n");
    uart_puts("  mcause=");
    uart_put_hex(frame->mcause);
    uart_puts("  mepc=");
    uart_put_hex(frame->mepc);
    uart_puts("\n");

    for (;;) {
        __asm__ volatile("wfi");
    }
}
