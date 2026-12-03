#include "trap.h"
#include "board.h"
#include "task.h"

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
