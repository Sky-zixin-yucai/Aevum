#ifndef FORTUNA_UART_H
#define FORTUNA_UART_H

#include "types.h"

void uart_putc(char c);
void uart_puts(const char *s);
void uart_put_u32(u32 value);
void uart_put_hex(u32 value);
void uart_enable_rx_irq(void);
void uart_handle_irq(void);

#endif
