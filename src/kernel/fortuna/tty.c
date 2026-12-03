#include "tty.h"

#include "drivers/uart.h"
#include "process.h"
#include "sched.h"

#define TTY_LINE_MAX 128u
#define TTY_QUEUE_LINES 4u

static char edit_buf[TTY_LINE_MAX];
static u32 edit_len;

static volatile char lines[TTY_QUEUE_LINES][TTY_LINE_MAX];
static volatile u32 line_lens[TTY_QUEUE_LINES];
static volatile u32 head;
static volatile u32 tail;
static volatile int interrupted;
static u32 console_session;
static u32 console_fg_pgrp;

void tty_init(void)
{
    edit_len = 0;
    head = 0;
    tail = 0;
    interrupted = 0;
    console_session = 0;
    console_fg_pgrp = 0;
}

int tty_claim_controlling(u32 sid, u32 pgid)
{
    if (sid == 0 || pgid == 0 || console_session != 0)
        return -1;
    console_session = sid;
    console_fg_pgrp = pgid;
    return 0;
}

u32 tty_foreground_pgrp(u32 sid)
{
    if (sid == 0 || sid != console_session)
        return 0;
    return console_fg_pgrp;
}

int tty_set_foreground(u32 sid, u32 pgid)
{
    if (sid == 0 || pgid == 0 || sid != console_session)
        return -1;
    console_fg_pgrp = pgid;
    return 0;
}

/*
 * F003.25：只有属于控制会话且不在前台进程组的进程才受作业控制。
 * 没有控制终端，或进程属于别的会话时，不拦截读写。
 */
int tty_process_is_foreground(const struct process *p)
{
    if (p == 0 || console_session == 0)
        return 1;
    if (p->desc.sid != console_session)
        return 1;
    return p->desc.pgid == console_fg_pgrp;
}

static int tty_job_signal(struct process *p, u32 sig)
{
    if (tty_process_is_foreground(p))
        return 0;
    if (process_signal_handler(p, sig) == FORTUNA_SIG_IGN)
        return 0;
    if (process_signal_send(p, sig) != 0)
        return 0;
    return -1;
}

int tty_check_read(struct process *p)
{
    return tty_job_signal(p, FORTUNA_SIGTTIN);
}

int tty_check_write(struct process *p)
{
    return tty_job_signal(p, FORTUNA_SIGTTOU);
}

static void queue_line(void)
{
    u32 next = (tail + 1u) % TTY_QUEUE_LINES;
    u32 i;

    if (next == head) {
        uart_putc('\a');
        return;
    }

    for (i = 0; i < edit_len; i++)
        lines[tail][i] = edit_buf[i];
    lines[tail][edit_len] = '\0';
    line_lens[tail] = edit_len;
    tail = next;
}

void tty_input(char c)
{
    if (c == '\r' || c == '\n') {
        uart_puts("\r\n");
        queue_line();
        edit_len = 0;
        return;
    }

    if (c == 0x7f || c == 0x08) {
        if (edit_len != 0) {
            edit_len--;
            uart_puts("\b \b");
        }
        return;
    }

    if (c == 0x03) {
        edit_len = 0;
        interrupted = 1;
        uart_puts("^C\r\n");
        return;
    }

    if (c < 0x20 || c > 0x7e)
        return;

    if (edit_len < TTY_LINE_MAX - 1u) {
        edit_buf[edit_len++] = c;
        uart_putc(c);
    } else {
        uart_putc('\a');
    }
}

int tty_read_line(char *buf, u32 cap)
{
    u32 i;

    for (;;) {
        if (interrupted) {
            interrupted = 0;
            return -1;
        }

        if (head != tail) {
            u32 count = line_lens[head];

            if (count >= cap)
                count = cap - 1u;
            for (i = 0; i < count; i++)
                buf[i] = lines[head][i];
            buf[count] = '\0';
            head = (head + 1u) % TTY_QUEUE_LINES;
            return (int)count;
        }

        if (process_signal_interrupt_pending(process_current()) != 0)
            return -3;

        /*
         * 当前还没有等待队列，shell 每 10 ms 轮询一次。
         * 这个延迟是 P2 的临时边界，后续接阻塞 read 时再换。
         */
        thread_sleep(1);
    }
}
