#include "uart.h"

#include "tty.h"

#define UART0_BASE 0x10000000u
#define UART_THR 0u
#define UART_IER 1u
#define UART_LSR 5u
#define UART_LSR_DR 0x01u
#define UART_LSR_THRE 0x20u

static volatile unsigned char *uart0 = (volatile unsigned char *)UART0_BASE;

void uart_putc(char c)
{
    while ((uart0[UART_LSR] & UART_LSR_THRE) == 0)
        ;
    uart0[UART_THR] = (unsigned char)c;
}

void uart_puts(const char *s)
{
    while (*s != '\0') {
        uart_putc(*s);
        s++;
    }
}

void uart_put_u32(u32 value)
{
    char digits[10];
    u32 count = 0;

    if (value == 0) {
        uart_putc('0');
        return;
    }

    while (value != 0) {
        digits[count++] = (char)('0' + (value % 10u));
        value /= 10u;
    }

    while (count != 0)
        uart_putc(digits[--count]);
}

void uart_put_hex(u32 value)
{
    static const char hex[] = "0123456789abcdef";
    int shift;

    for (shift = 28; shift >= 0; shift -= 4)
        uart_putc(hex[(value >> shift) & 0xfu]);
}

void uart_enable_rx_irq(void)
{
    uart0[UART_IER] = 0x01u;
}

void uart_handle_irq(void)
{
    while ((uart0[UART_LSR] & UART_LSR_DR) != 0) {
        char c = (char)uart0[UART_THR];

        tty_input(c);
    }
}
