#ifndef FORTUNA_UART_H
#define FORTUNA_UART_H

#include "types.h"

void uart_putc(char c);
void uart_puts(const char *s);
void uart_put_u32(u32 value);
void uart_put_hex(u32 value);
void uart_enable_rx_irq(void);
void uart_handle_irq(void);
void uart_poll(void);

/*
 * S31 的轮询接收。它不是 16550：LSR 读不到状态，所以用 UART_STATUS(0x1C)
 * 的 rxfifo_cnt 判断有没有字节，再从 FIFO(0x00) 取一个。
 *   uart_getc()        -1 表示空的，0..255 是取到的字节
 *   uart_rx_status()    原始 STATUS 寄存器，诊断用
 *   uart_reg_read(off)  按字读任意偏移，上板时确认位定义用
 * 其它板子上这三个退化成 LSR 版本（uart_getc 读 LSR.DR）。
 */
int uart_getc(void);
u32 uart_rx_status(void);
u32 uart_reg_read(u32 off);

/*
 * TCSBRK 的 0 参数需要真实拉低 TX。16550 兼容 UART 用 LCR bit 6 产生
 * break；保持一个字符以上的时间后恢复，避免只改寄存器却没有总线波形。
 */
void uart_send_break(void);

/* 通用路径状态帧：A5 5A 05 0D + 13*i32 LE + XOR CRC（仅调试输出）。 */
void uart_path_frame(const s32 *values, u32 count);

#endif
