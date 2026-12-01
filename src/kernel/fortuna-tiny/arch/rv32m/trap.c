#include "trap.h"
#include "board.h"

static inline void write_mtvec(uintptr_t value)
{
    __asm__ volatile("csrw mtvec, %0" : : "r"(value));
}

void trap_init(void)
{
    extern void trap_entry(void);

    write_mtvec((uintptr_t)trap_entry);
}

void trap_handler(trap_frame_t *frame)
{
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
