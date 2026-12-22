#include "uart.h"

#include <stddef.h>

#include "platform.h"
#include "status.h"
#if !defined(BOARD_ESP32S31)
#include "tty.h"
#else
#include "time_s31.h"
#endif

#define UART_THR 0u
#define UART_IER 1u
#define UART_LCR 3u
#define UART_LSR 5u
#define UART_LSR_DR 0x01u
#define UART_LSR_BI 0x10u
#define UART_LSR_THRE 0x20u
#define UART_LCR_BREAK 0x40u

#define FRAME_MAX_VALUES 16u

static volatile unsigned char *uart0 = (volatile unsigned char *)PLATFORM_UART_BASE;

#if defined(BOARD_ESP32S31)
/*
 * S31 的 UART 不是 16550：THR 在偏移 0 可用，但 LSR（偏移 5）读不到状态，
 * THRE 这一位恒为 0。第一版按 16550 轮询，结果是开机全静音——等发送就绪
 * 的循环永远出不来。
 *
 * 在拿到状态寄存器的位定义之前，用"直写 + 字距等待"。等待按周期算，
 * 不按空转次数：一次空转花几个周期取决于编译器和优化，改一行代码就会
 * 变，而 UART 只认时间。
 *
 * 115200 8N1 每字符 10 位，每位的周期数是 S31_CPU_HZ / 115200；再留半
 * 个字符位的余量。CPU 频率改成真实值（80 MHz，实测见 time_s31.h）之后，
 * 这个宏自己跟着走，不用再手工试数。
 */
#define UART_TX_BIT_CYCLES (S31_CPU_HZ / 115200u)
#define UART_TX_CHAR_CYCLES (UART_TX_BIT_CYCLES * 10u + (UART_TX_BIT_CYCLES / 2u))

static u32 uart_cycles(void)
{
    u32 v;

    __asm__ volatile("rdcycle %0" : "=r"(v));
    return v;
}

void uart_putc(char c)
{
    u32 start;

    uart0[UART_THR] = (unsigned char)c;
    start = uart_cycles();
    while ((u32)(uart_cycles() - start) < UART_TX_CHAR_CYCLES)
        ;
}
#else
void uart_putc(char c)
{
    while ((uart0[UART_LSR] & UART_LSR_THRE) == 0)
        ;
    uart0[UART_THR] = (unsigned char)c;
}
#endif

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

#if defined(BOARD_ESP32S31)
/*
 * 接收路径在 S31 上不是"没有"，而是"不能用 LSR 判断"：这颗 UART 的状态
 * 在 UART_STATUS(0x1C) 里，bit[7:0] 是 rxfifo_cnt，bit[23:16] 是 txfifo_cnt；
 * 数据本身还是从偏移 0 进 FIFO。第一版按 16550 去等 LSR.DR，永远等不到，
 * 于是被记成"接收整体缺席"。
 *
 * 这里只做轮询，不开中断：CLIC 那一套已经用在 TIMG0 上，接收进中断会让
 * 硬实时那条线的时序多一个不确定来源，而命令行是"人发的"，10 ms 的粒度
 * 完全够。取到的字节交给 uart_rx_line()（主循环）拼行解析。
 */
#define UART_STATUS 0x1cu
#define UART_RXCNT_MASK 0xffu

int uart_getc(void)
{
    u32 st = *(volatile u32 *)(uart0 + UART_STATUS);

    if ((st & UART_RXCNT_MASK) == 0u)
        return -1;
    return (int)(*(volatile u32 *)uart0 & 0xffu);
}

u32 uart_rx_status(void)
{
    return *(volatile u32 *)(uart0 + UART_STATUS);
}

u32 uart_reg_read(u32 off)
{
    return *(volatile u32 *)(uart0 + off);
}

void uart_enable_rx_irq(void)
{
}

void uart_handle_irq(void)
{
}

void uart_poll(void)
{
}
#else
int uart_getc(void)
{
    if ((uart0[UART_LSR] & UART_LSR_DR) == 0u)
        return -1;
    return (int)uart0[UART_THR];
}

u32 uart_rx_status(void)
{
    return (u32)uart0[UART_LSR];
}

u32 uart_reg_read(u32 off)
{
    return (u32)uart0[off];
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
#endif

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
