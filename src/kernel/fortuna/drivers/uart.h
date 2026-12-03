#ifndef FORTUNA_UART_H
#define FORTUNA_UART_H

#include "types.h"

void uart_putc(char c);
void uart_puts(const char *s);
void uart_put_u32(u32 value);
void uart_put_hex(u32 value);
void uart_enable_rx_irq(void);
void uart_handle_irq(void);

/* 通用路径状态帧：A5 5A 05 0D + 13*i32 LE + XOR CRC（仅调试输出）。 */
void uart_path_frame(const s32 *values, u32 count);

#endif
