#ifndef FORTUNA_TINY_UART_H
#define FORTUNA_TINY_UART_H

#include "types.h"

void uart_init(void);
void uart_putc(char c);
void uart_puts(const char *text);
void uart_put_hex(uint32_t value);
void uart_put_u32(uint32_t value);

#endif
