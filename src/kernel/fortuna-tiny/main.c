#include "board.h"
#include "config.h"
#include "task.h"
#include "trap.h"

static void busy_wait(void);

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
    uart_puts("  leds      : GPIO");
    uart_put_u32(BOARD_LED_STATUS_GPIO);
    uart_puts("/");
    uart_put_u32(BOARD_LED_AUX_GPIO);
    uart_puts(" active-high\n");
    uart_puts("  stage     : P0-1 boot + trap + static task table\n");
    uart_puts("  image     : tools/make-image.ps1 -> build/fortuna-tiny-image.bin\n");
    uart_puts("\n");

    /*
     * Board bring-up heartbeat.  This is a rough busy-wait, not a timer:
     * it only proves that the CPU reaches main() and can toggle a GPIO.
     */
    for (;;) {
        board_led_set(BOARD_LED_STATUS, true);
        busy_wait();
        board_led_set(BOARD_LED_STATUS, false);
        busy_wait();
    }
}

static void busy_wait(void)
{
    for (volatile uint32_t i = 0; i < 3000000u; ++i) {
        __asm__ volatile("nop");
    }
}
