#include "drivers/plic.h"
#include "drivers/uart.h"
#include "sched.h"
#include "trap.h"
#include "vm.h"

extern char user_entry[];
extern char __user_stack_top[];

static void low_thread(void *arg)
{
    (void)arg;
    for (;;) {
        uart_putc('L');
        thread_sleep(5);
    }
}

static void high_thread(void *arg)
{
    (void)arg;
    for (;;) {
        uart_putc('H');
        thread_sleep(10);
    }
}

int main(void)
{
    uart_puts("Fortuna S-mode boot\n");

    sched_init();
    vm_init();
    trap_init();
    plic_init();
    uart_enable_rx_irq();

    if (thread_create(low_thread, 0, 1) == 0 ||
        thread_create(high_thread, 0, 5) == 0 ||
        thread_create_user((u32)user_entry, (u32)__user_stack_top, 7) == 0) {
        uart_puts("Fortuna: thread create failed\n");
    }

    vm_enable();
    uart_puts("threads ready\n");
    timer_start();

    thread_exit();
}
