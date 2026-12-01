#include "board.h"

#define GPIO_BASE 0x60004000u
#define GPIO_OUT_W1TS_REG 0x08u
#define GPIO_OUT_W1TC_REG 0x0cu
#define GPIO_ENABLE_W1TS_REG 0x24u

#define GPIO_REG(offset) (*(volatile uint32_t *)(GPIO_BASE + (offset)))

static void gpio_output(uint32_t pin, bool on)
{
    GPIO_REG(on ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG) = 1u << pin;
}

static void gpio_output_enable(uint32_t pin)
{
    GPIO_REG(GPIO_ENABLE_W1TS_REG) = 1u << pin;
}

static void board_led_init(void)
{
    /* Drive both LEDs low before enabling the output buffers. */
    gpio_output(BOARD_LED_STATUS_GPIO, false);
    gpio_output(BOARD_LED_AUX_GPIO, false);
    gpio_output_enable(BOARD_LED_STATUS_GPIO);
    gpio_output_enable(BOARD_LED_AUX_GPIO);
}

void board_init(void)
{
    /*
     * UART0 is brought out through the on-board USB-UART bridge.  The ROM
     * already leaves it at 115200 8N1; uart_init() makes that explicit.
     */
    uart_init();
    board_led_init();
}

void board_led_set(board_led_t led, bool on)
{
    if (led == BOARD_LED_STATUS) {
        gpio_output(BOARD_LED_STATUS_GPIO, on);
    } else if (led == BOARD_LED_AUX) {
        gpio_output(BOARD_LED_AUX_GPIO, on);
    }
}
