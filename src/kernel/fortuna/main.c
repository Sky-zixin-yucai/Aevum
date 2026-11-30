#include "drivers/plic.h"
#include "drivers/uart.h"
#include "ramfs.h"
#include "sched.h"
#include "shell.h"
#include "trap.h"
#include "tty.h"
#include "vm.h"

extern char user_entry[];
extern char __user_stack_top[];

int main(void)
{
    uart_puts("Fortuna S-mode boot\n");

    sched_init();
    vm_init();
    trap_init();
    plic_init();
    tty_init();
    ramfs_init();
    uart_enable_rx_irq();

    if (thread_create(shell_main, 0, 4) == 0 ||
        thread_create_user((u32)user_entry, (u32)__user_stack_top, 7) == 0) {
        uart_puts("Fortuna: thread create failed\n");
    }

    vm_enable();
    uart_puts("shell ready\n");
    timer_start();

    thread_exit();
}
