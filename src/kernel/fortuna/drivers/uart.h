#ifndef FORTUNA_UART_H
#define FORTUNA_UART_H

#include "types.h"

#define UART_CMD_NONE 0u
#define UART_CMD_PATH 1u

struct uart_command {
    u32 type;
    u32 kind;
    s32 values[8];
};

void uart_putc(char c);
void uart_puts(const char *s);
void uart_put_u32(u32 value);
void uart_put_hex(u32 value);
void uart_enable_rx_irq(void);
void uart_handle_irq(void);

/* 中断里只做收字节和组包；控制任务用这个接口取走最后一条命令。 */
int uart_poll_command(struct uart_command *out);

/* 通用路径状态帧：A5 5A 05 0D + 13*i32 LE + XOR CRC。 */
void uart_path_frame(const s32 *values, u32 count);

#endif
