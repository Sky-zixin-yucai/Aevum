#include "uart.h"
#include "config.h"

#define UART0_BASE 0x60000000u

#define UART_REG(offset) (*(volatile uint32_t *)(UART0_BASE + (offset)))

#define UART_FIFO_REG    0x00u
#define UART_CLKDIV_REG  0x14u
#define UART_STATUS_REG  0x1cu
#define UART_CONF0_REG   0x20u

/* UART_STATUS.TXFIFO_CNT is bits [25:16]. */
#define UART_TXFIFO_CNT_SHIFT 16u
#define UART_TXFIFO_CNT_MASK  0x3ffu

#define UART_TXFIFO_LIMIT 64u

/*
 * 80 MHz APB / 115200 = 694.444.  The low 12 bits are the integer divider
 * and bits [23:20] are the 4-bit fractional part.
 */
#define UART_CLKDIV_VALUE (694u | (7u << 20))

/* CONF0: MEM_CLK_EN | CLK_EN | 8 data bits | 1 stop bit | no parity. */
#define UART_CONF0_VALUE ((1u << 28) | (1u << 25) | (3u << 2) | (1u << 4))

static void uart_wait_tx_space(void)
{
    while (((UART_REG(UART_STATUS_REG) >> UART_TXFIFO_CNT_SHIFT) &
            UART_TXFIFO_CNT_MASK) >= UART_TXFIFO_LIMIT) {
        __asm__ volatile("nop");
    }
}

void uart_init(void)
{
    UART_REG(UART_CONF0_REG) = UART_CONF0_VALUE;
    UART_REG(UART_CLKDIV_REG) = UART_CLKDIV_VALUE;
}

void uart_putc(char c)
{
    uart_wait_tx_space();
    UART_REG(UART_FIFO_REG) = (uint32_t)(uint8_t)c;
}

void uart_puts(const char *text)
{
    while (*text != '\0') {
        if (*text == '\n') {
            uart_putc('\r');
        }
        uart_putc(*text++);
    }
}

void uart_put_hex(uint32_t value)
{
    int shift;

    for (shift = 28; shift >= 0; shift -= 4) {
        uint32_t nibble = (value >> (uint32_t)shift) & 0xfu;

        uart_putc((char)(nibble < 10u ? ('0' + nibble) : ('a' + nibble - 10u)));
    }
}

void uart_put_u32(uint32_t value)
{
    char digits[10];
    uint32_t count = 0;

    if (value == 0u) {
        uart_putc('0');
        return;
    }

    while (value != 0u && count < 10u) {
        digits[count++] = (char)('0' + (value % 10u));
        value /= 10u;
    }

    while (count > 0u) {
        uart_putc(digits[--count]);
    }
}
