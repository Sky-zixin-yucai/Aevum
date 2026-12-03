#include "uart.h"

#include "tty.h"

#define UART0_BASE 0x10000000u
#define UART_THR 0u
#define UART_IER 1u
#define UART_LSR 5u
#define UART_LSR_DR 0x01u
#define UART_LSR_THRE 0x20u

#define FRAME_SYNC0 0xA5u
#define FRAME_SYNC1 0x5Au
#define FRAME_TYPE_PATH 0x05u
#define FRAME_PATH_COUNT 13u
#define FRAME_HDR 4u
#define FRAME_MAX_VALUES 16u

#define PATH_CMD_BYTES (1u + 8u * 4u)

static volatile unsigned char *uart0 = (volatile unsigned char *)UART0_BASE;

static volatile u8 cmd_mode;
static volatile u8 cmd_len;
static u8 cmd_buf[PATH_CMD_BYTES];
static volatile u8 cmd_ready;
static struct uart_command cmd_pending;

static u32 irq_save(void)
{
    u32 old;

    __asm__ volatile("csrrc %0, sstatus, %1" : "=r"(old) : "r"(2u));
    return old;
}

static void irq_restore(u32 old)
{
    if ((old & 2u) != 0u)
        __asm__ volatile("csrs sstatus, %0" : : "r"(2u));
}

static s32 cmd_i32(const u8 *p)
{
    u32 v = (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
            ((u32)p[3] << 24);

    return (s32)v;
}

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
        u8 c = (u8)uart0[UART_THR];

        if (cmd_mode == 0u) {
            if (c == (u8)'P') {
                cmd_mode = 1u;
                cmd_len = 0u;
                continue;
            }
            tty_input((char)c);
            continue;
        }

        cmd_buf[cmd_len++] = c;
        if (cmd_len == PATH_CMD_BYTES) {
            u8 kind = cmd_buf[0];
            u8 i;

            cmd_mode = 0u;
            if (kind == 1u || kind == 2u) {
                cmd_pending.type = UART_CMD_PATH;
                cmd_pending.kind = kind;
                for (i = 0; i < 8u; i++)
                    cmd_pending.values[i] = cmd_i32(&cmd_buf[1u + i * 4u]);
                cmd_ready = 1u;
            }
        }
    }
}

int uart_poll_command(struct uart_command *out)
{
    u32 old;
    u32 i;

    if (out == 0)
        return 0;
    old = irq_save();
    if (cmd_ready == 0u) {
        irq_restore(old);
        return 0;
    }
    out->type = cmd_pending.type;
    out->kind = cmd_pending.kind;
    for (i = 0; i < 8u; i++)
        out->values[i] = cmd_pending.values[i];
    cmd_pending.type = UART_CMD_NONE;
    cmd_ready = 0u;
    irq_restore(old);
    return 1;
}

void uart_path_frame(const s32 *values, u32 count)
{
    u8 frame[FRAME_HDR + FRAME_MAX_VALUES * 4u + 1u];
    u8 crc = 0u;
    u32 total;
    u32 i;

    if (values == 0 || count == 0u || count > FRAME_MAX_VALUES)
        return;

    frame[0] = FRAME_SYNC0;
    frame[1] = FRAME_SYNC1;
    frame[2] = FRAME_TYPE_PATH;
    frame[3] = (u8)count;
    for (i = 0; i < count; i++) {
        u32 v = (u32)values[i];

        frame[FRAME_HDR + i * 4u + 0u] = (u8)(v & 0xFFu);
        frame[FRAME_HDR + i * 4u + 1u] = (u8)((v >> 8) & 0xFFu);
        frame[FRAME_HDR + i * 4u + 2u] = (u8)((v >> 16) & 0xFFu);
        frame[FRAME_HDR + i * 4u + 3u] = (u8)((v >> 24) & 0xFFu);
    }
    total = FRAME_HDR + count * 4u;
    for (i = 0; i < total; i++)
        crc ^= frame[i];
    frame[total] = crc;
    for (i = 0; i <= total; i++)
        uart_putc((char)frame[i]);
}
