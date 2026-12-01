#include "board.h"
#include "config.h"
#include "task.h"
#include "trap.h"

int main(void)
{
    trap_init();
    board_init();
    task_init();

    uart_puts("\n");
    uart_puts("Fortuna Tiny / ");
    uart_puts(CONFIG_BOARD_NAME);
    uart_puts("\n");
    uart_puts("  mode      : M-mode, no MMU, no VFS\n");
    uart_puts("  cpu/apb   : ");
    uart_put_u32(CONFIG_CPU_HZ / 1000000u);
    uart_puts(" MHz / ");
    uart_put_u32(CONFIG_APB_HZ / 1000000u);
    uart_puts(" MHz\n");
    uart_puts("  tick      : ");
    uart_put_u32(CONFIG_TICK_HZ);
    uart_puts(" Hz (target)\n");
    uart_puts("  tasks     : ");
    uart_put_u32(task_count());
    uart_puts(" static slots\n");
    uart_puts("  console   : UART0 GPIO");
    uart_put_u32(BOARD_UART0_TX_GPIO);
    uart_puts("/");
    uart_put_u32(BOARD_UART0_RX_GPIO);
    uart_puts(" @115200\n");
    uart_puts("  stage     : P0-1 boot + trap + static task table\n");
    uart_puts("  warning   : RAM-linked ELF, not yet a flashable ESP image\n");
    uart_puts("\n");

    for (;;) {
        __asm__ volatile("wfi");
    }
}
