#include "trap.h"
#include "board.h"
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
            if (next != NULL)
                return next;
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
     * M-mode ecall is the cooperative yield.  The epilogue in trap.S uses
     * the returned frame pointer as the next task's stack.
     */
    if (frame->mcause == 11u) {
        trap_frame_t *next = sched_yield_frame();

        if (next != NULL) {
            return next;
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
