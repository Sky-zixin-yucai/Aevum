#include "uart.h"

#include <stddef.h>

#include "status.h"
#include "tty.h"

#define UART0_BASE 0x10000000u
#define UART_THR 0u
#define UART_IER 1u
#define UART_LCR 3u
#define UART_LSR 5u
#define UART_LSR_DR 0x01u
#define UART_LSR_BI 0x10u
#define UART_LSR_THRE 0x20u
#define UART_LCR_BREAK 0x40u

#define FRAME_MAX_VALUES 16u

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

void libc_console_write(const char *text, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++)
        uart_putc(text[i]);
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
    uart0[UART_LCR] = 0x03u;
    uart0[UART_IER] = 0x01u;
}

void uart_handle_irq(void)
{
    u8 lsr = uart0[UART_LSR];

    while ((lsr & UART_LSR_DR) != 0) {
        u8 c = (u8)uart0[UART_THR];

        tty_input((char)c);
        lsr = uart0[UART_LSR];
    }
    if ((lsr & UART_LSR_BI) != 0)
        tty_break();
}

void uart_poll(void)
{
    u8 lsr = uart0[UART_LSR];

    if ((lsr & (UART_LSR_DR | UART_LSR_BI)) != 0)
        uart_handle_irq();
}

void uart_send_break(void)
{
    u8 lcr = uart0[UART_LCR];
    volatile u32 i;

    uart0[UART_LCR] = (unsigned char)(lcr | UART_LCR_BREAK);
    /* 115200 8N1 一个字符约 87 us；这里留出足够长的低电平。 */
    for (i = 0; i < 40000u; i++)
        ;
    uart0[UART_LCR] = lcr;
}

void uart_path_frame(const s32 *values, u32 count)
{
    u8 frame[STATUS_FRAME_MAX];
    u32 len = 0;
    u32 i;

    if (values == 0 || count == 0u || count > FRAME_MAX_VALUES)
        return;
    if (status_path_encode(values, count, frame, sizeof(frame), &len) != 0)
        return;
    for (i = 0; i < len; i++)
        uart_putc((char)frame[i]);
}
