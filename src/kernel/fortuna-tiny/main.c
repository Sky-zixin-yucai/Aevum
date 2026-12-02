#include "board.h"
#include "config.h"
#include "task.h"
#include "timebase.h"
#include "trap.h"

int main(void)
{
    trap_init();
    timebase_init();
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
    uart_puts(" Hz (software, SYSTIMER ");
    uart_put_u32(CONFIG_SYSTIMER_HZ / 1000000u);
    uart_puts(" MHz)\n");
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
    uart_puts("  stage     : P0-2 SYSTIMER timebase + 100 Hz software tick\n");
    uart_puts("  image     : tools/make-image.ps1 -> build/fortuna-tiny-image.bin\n");
    uart_puts("\n");

    {
        uint32_t next_tick = timebase_ticks();
        uint32_t next_heartbeat = timebase_ticks();
        uint32_t next_report = timebase_ticks();
        bool led_on = false;

        /*
         * Bench loop: the SYSTIMER gives a real 16 MHz time base, but the
         * scheduler is still driven by polling.  This is a 100 Hz software
         * tick, not a preemptive timer interrupt yet.
         */
        for (;;) {
            uint32_t now = timebase_ticks();

            if ((uint32_t)(now - next_tick) >= CONFIG_TICK_TICKS) {
                next_tick += CONFIG_TICK_TICKS;
                sched_tick();
            }

            if ((uint32_t)(now - next_heartbeat) >=
                (CONFIG_SYSTIMER_HZ / 2u)) {
                next_heartbeat += CONFIG_SYSTIMER_HZ / 2u;
                led_on = !led_on;
                board_led_set(BOARD_LED_STATUS, led_on);
            }

            if ((uint32_t)(now - next_report) >= CONFIG_SYSTIMER_HZ) {
                int current;

                next_report += CONFIG_SYSTIMER_HZ;
                uart_puts("  tick=");
                uart_put_u32(sched_ticks());
                uart_puts("  current=");
                current = sched_current();
                if (current < 0) {
                    uart_puts("-");
                } else {
                    uart_put_u32((uint32_t)current);
                }
                uart_puts("\n");
            }
        }
    }
}
