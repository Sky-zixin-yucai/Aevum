#include "tty.h"

#include <string.h>

#include "drivers/uart.h"
#include "process.h"
#include "sched.h"

#define TTY_LINE_MAX 128u
#define TTY_QUEUE_LINES 4u
#define TTY_HISTORY_LINES 8u
#define TTY_PROMPT_MAX 64u

/*
 * 行规程按 Linux canonical tty + readline 的常用按键工作：
 * 光标移动、插入/删除、历史、Ctrl-U/K/W/Y、Ctrl-C/Z、Home/End、方向键。
 * 输入缓冲和显示都在内核完成，用户态 read(2) 仍然只看到一整行。
 */
static char edit_buf[TTY_LINE_MAX];
static u32 edit_len;
static u32 edit_pos;
static int insert_mode = 1;

static char edit_prompt[TTY_PROMPT_MAX];
static u32 edit_prompt_len;

static char history[TTY_HISTORY_LINES][TTY_LINE_MAX];
static u32 history_count;
static u32 history_start;
static int history_pos; /* -1 表示当前是新行，否则是 history 的逻辑下标 */
static char history_draft[TTY_LINE_MAX];
static u32 history_draft_len;

static char kill_buf[TTY_LINE_MAX];
static u32 kill_len;

/* 0 普通，1 收到 ESC，2 CSI，3 SS3。 */
static u8 escape_state;
static char escape_buf[8];
static u32 escape_len;

static volatile char lines[TTY_QUEUE_LINES][TTY_LINE_MAX];
static volatile u32 line_lens[TTY_QUEUE_LINES];
static volatile u32 head;
static volatile u32 tail;
static volatile int interrupted;
static volatile int eof_pending;

/*
 * 控制台已经输出的最后一行。shell 先写 prompt 再 read，行规程用这段
 * 文本重画光标，不要求用户态额外注册 prompt，也不引入私有 ioctl。
 */
static char console_prefix[TTY_PROMPT_MAX];
static u32 console_prefix_len;
static u8 console_escape;

static u32 console_session;
static u32 console_fg_pgrp;
static u32 console_owner_pgrp;

static void out_char(char c)
{
    uart_putc(c);
}

static void out_n(const char *s, u32 n)
{
    u32 i;

    for (i = 0; i < n; i++)
        out_char(s[i]);
}

static void out_str(const char *s)
{
    while (*s != '\0') {
        out_char(*s);
        s++;
    }
}

static void out_u32(u32 value)
{
    char digits[10];
    u32 count = 0;

    if (value == 0) {
        out_char('0');
        return;
    }
    while (value != 0) {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    }
    while (count != 0)
        out_char(digits[--count]);
}

static void beep(void)
{
    out_char('\a');
}

static int text_equal(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static void cursor_left(u32 count)
{
    if (count == 0)
        return;
    out_str("\033[");
    out_u32(count);
    out_char('D');
}

static void cursor_right(u32 count)
{
    if (count == 0)
        return;
    out_str("\033[");
    out_u32(count);
    out_char('C');
}

static void cursor_home(void)
{
    if (edit_pos != 0)
        cursor_left(edit_pos);
    edit_pos = 0;
}

static void cursor_end(void)
{
    if (edit_pos < edit_len)
        cursor_right(edit_len - edit_pos);
    edit_pos = edit_len;
}

static void redraw_line(void)
{
    out_str("\r\033[2K");
    out_n(edit_prompt, edit_prompt_len);
    out_n(edit_buf, edit_len);
    if (edit_pos < edit_len)
        cursor_left(edit_len - edit_pos);
}

static void track_console(char c)
{
    if (console_escape == 1u) {
        console_escape = (c == '[' || c == 'O') ? 2u : 0u;
        return;
    }
    if (console_escape == 2u) {
        if (c >= 0x40 && c <= 0x7e)
            console_escape = 0u;
        return;
    }
    if (c == 0x1b) {
        console_escape = 1u;
        return;
    }
    if (c == '\r' || c == '\n') {
        console_prefix_len = 0;
        return;
    }
    if (c == '\b') {
        if (console_prefix_len != 0)
            console_prefix_len--;
        return;
    }
    if (c >= 0x20 && c <= 0x7e) {
        if (console_prefix_len < TTY_PROMPT_MAX - 1u)
            console_prefix[console_prefix_len++] = c;
    }
}

void tty_write(const char *buf, u32 len)
{
    u32 i;

    if (buf == 0)
        return;
    for (i = 0; i < len; i++) {
        out_char(buf[i]);
        track_console(buf[i]);
    }
}

static void history_copy_to_edit(const char *line, u32 len)
{
    if (len >= TTY_LINE_MAX)
        len = TTY_LINE_MAX - 1u;
    memmove(edit_buf, line, len);
    edit_len = len;
    edit_pos = edit_len;
    redraw_line();
}

static const char *history_at(u32 index)
{
    return history[(history_start + index) % TTY_HISTORY_LINES];
}

static int history_same_as_last(const char *line, u32 len)
{
    u32 last;

    if (history_count == 0 || len >= TTY_LINE_MAX)
        return 0;
    last = (history_start + history_count - 1u) % TTY_HISTORY_LINES;
    {
        const char *old = history[last];
        u32 i;

        for (i = 0; i < len; i++) {
            if (old[i] != line[i])
                return 0;
        }
        return old[len] == '\0';
    }
}

static void history_add(const char *line, u32 len)
{
    u32 slot;

    if (len == 0 || len >= TTY_LINE_MAX)
        return;
    if (history_same_as_last(line, len))
        return;

    if (history_count < TTY_HISTORY_LINES) {
        slot = (history_start + history_count) % TTY_HISTORY_LINES;
        history_count++;
    } else {
        slot = history_start;
        history_start = (history_start + 1u) % TTY_HISTORY_LINES;
    }
    memmove(history[slot], line, len);
    history[slot][len] = '\0';
}

static void history_save_draft(void)
{
    memmove(history_draft, edit_buf, edit_len);
    history_draft_len = edit_len;
}

static void history_prev(void)
{
    if (history_count == 0) {
        beep();
        return;
    }
    if (history_pos < 0) {
        history_save_draft();
        history_pos = (int)history_count;
    }
    if (history_pos == 0) {
        beep();
        return;
    }
    history_pos--;
    history_copy_to_edit(history_at((u32)history_pos),
                         (u32)strlen(history_at((u32)history_pos)));
}

static void history_next(void)
{
    if (history_pos < 0) {
        beep();
        return;
    }
    if ((u32)(history_pos + 1) < history_count) {
        history_pos++;
        history_copy_to_edit(history_at((u32)history_pos),
                             (u32)strlen(history_at((u32)history_pos)));
        return;
    }
    history_pos = -1;
    history_copy_to_edit(history_draft, history_draft_len);
}

static void kill_range(u32 start, u32 end)
{
    if (start >= end || end > edit_len)
        return;
    kill_len = end - start;
    memmove(kill_buf, edit_buf + start, kill_len);
    memmove(edit_buf + start, edit_buf + end, edit_len - end);
    edit_len -= end - start;
    edit_pos = start;
    redraw_line();
}

static void kill_to_end(void)
{
    if (edit_pos == edit_len) {
        beep();
        return;
    }
    kill_len = edit_len - edit_pos;
    memmove(kill_buf, edit_buf + edit_pos, kill_len);
    edit_len = edit_pos;
    out_str("\033[K");
}

static void kill_to_start(void)
{
    if (edit_pos == 0) {
        beep();
        return;
    }
    kill_range(0, edit_pos);
}

static void kill_word(void)
{
    u32 start = edit_pos;

    while (start != 0 &&
           (edit_buf[start - 1u] == ' ' || edit_buf[start - 1u] == '\t'))
        start--;
    while (start != 0 && edit_buf[start - 1u] != ' ' &&
           edit_buf[start - 1u] != '\t')
        start--;
    if (start == edit_pos) {
        beep();
        return;
    }
    kill_range(start, edit_pos);
}

static void yank(void)
{
    u32 tail;

    if (kill_len == 0) {
        beep();
        return;
    }
    if (edit_len + kill_len >= TTY_LINE_MAX) {
        beep();
        return;
    }
    memmove(edit_buf + edit_pos + kill_len, edit_buf + edit_pos,
            edit_len - edit_pos);
    memmove(edit_buf + edit_pos, kill_buf, kill_len);
    edit_len += kill_len;
    tail = edit_len - edit_pos - kill_len;
    out_n(kill_buf, kill_len);
    out_n(edit_buf + edit_pos + kill_len, tail);
    if (tail != 0)
        cursor_left(tail);
    edit_pos += kill_len;
}

static void word_left(void)
{
    u32 start = edit_pos;

    while (start != 0 && edit_buf[start - 1u] == ' ')
        start--;
    while (start != 0 && edit_buf[start - 1u] != ' ')
        start--;
    if (start < edit_pos) {
        cursor_left(edit_pos - start);
        edit_pos = start;
    }
}

static void word_right(void)
{
    u32 end = edit_pos;

    while (end < edit_len && edit_buf[end] == ' ')
        end++;
    while (end < edit_len && edit_buf[end] != ' ')
        end++;
    if (end > edit_pos) {
        cursor_right(end - edit_pos);
        edit_pos = end;
    }
}

static void insert_char(char c)
{
    u32 tail;

    if (edit_len >= TTY_LINE_MAX - 1u) {
        beep();
        return;
    }
    if (!insert_mode && edit_pos < edit_len) {
        edit_buf[edit_pos++] = c;
        out_char(c);
        return;
    }

    memmove(edit_buf + edit_pos + 1u, edit_buf + edit_pos,
            edit_len - edit_pos);
    edit_buf[edit_pos] = c;
    edit_len++;
    tail = edit_len - edit_pos - 1u;
    out_char(c);
    if (tail != 0) {
        out_n(edit_buf + edit_pos + 1u, tail);
        cursor_left(tail);
    }
    edit_pos++;
}

static void backspace(void)
{
    u32 tail;

    if (edit_pos == 0) {
        beep();
        return;
    }
    if (edit_pos == edit_len) {
        edit_len--;
        edit_pos--;
        out_str("\b \b");
        return;
    }
    edit_pos--;
    edit_len--;
    memmove(edit_buf + edit_pos, edit_buf + edit_pos + 1u,
            edit_len - edit_pos);
    tail = edit_len - edit_pos;
    cursor_left(1);
    out_n(edit_buf + edit_pos, tail);
    out_char(' ');
    cursor_left(tail + 1u);
}

static void delete_at_cursor(void)
{
    u32 tail;

    if (edit_pos >= edit_len) {
        beep();
        return;
    }
    memmove(edit_buf + edit_pos, edit_buf + edit_pos + 1u,
            edit_len - edit_pos - 1u);
    edit_len--;
    tail = edit_len - edit_pos;
    out_n(edit_buf + edit_pos, tail);
    out_char(' ');
    cursor_left(tail + 1u);
}

static void queue_line(void)
{
    u32 next = (tail + 1u) % TTY_QUEUE_LINES;
    u32 i;

    if (next == head) {
        beep();
        return;
    }

    for (i = 0; i < edit_len; i++)
        lines[tail][i] = edit_buf[i];
    lines[tail][edit_len] = '\0';
    line_lens[tail] = edit_len;
    tail = next;
}

static void queue_eof(void)
{
    eof_pending = 1;
}

static void accept_line(void)
{
    out_str("\r\n");
    /* 新行开始，旧 prompt 不再属于控制台最后一行。 */
    console_prefix_len = 0;
    queue_line();
    history_add(edit_buf, edit_len);
    edit_len = 0;
    edit_pos = 0;
    history_pos = -1;
}

static void abort_line(void)
{
    out_str("^C\r\n");
    console_prefix_len = 0;
    edit_len = 0;
    edit_pos = 0;
    history_pos = -1;
    eof_pending = 0;
}

static void signal_foreground(u32 sig)
{
    u32 i;
    u32 pgid = console_fg_pgrp;

    if (pgid == 0)
        return;
    for (i = 0; i < process_capacity(); i++) {
        struct process *p = process_at(i);

        if (p == 0 || p->desc.state == PROCESS_UNUSED ||
            p->desc.state == PROCESS_ZOMBIE)
            continue;
        if (process_getpgid(p) == pgid)
            (void)process_signal_send(p, sig);
    }
}

static void handle_ctrl_c(void)
{
    abort_line();
    /*
     * prompt 处的 Ctrl-C 只中断 shell 的 read，由 shell 自己重新出提示。
     * 前台子进程存在时投递 SIGINT，和 Linux 的前台进程组语义一致。
     */
    if (console_fg_pgrp == 0 || console_fg_pgrp == console_owner_pgrp)
        interrupted = 1;
    else
        signal_foreground(FORTUNA_SIGINT);
}

static void handle_ctrl_z(void)
{
    if (console_owner_pgrp != 0 && console_fg_pgrp == console_owner_pgrp)
        return;
    signal_foreground(FORTUNA_SIGTSTP);
}

static void handle_ctrl_d(void)
{
    if (edit_len == 0) {
        queue_eof();
        return;
    }
    if (edit_pos < edit_len) {
        delete_at_cursor();
        return;
    }
    accept_line();
}

static void handle_ctrl_l(void)
{
    out_str("\033[2J\033[H");
    redraw_line();
}

static void finish_escape(char final)
{
    if (text_equal(escape_buf, "1;5") && final == 'D') {
        word_left();
        return;
    }
    if (text_equal(escape_buf, "1;5") && final == 'C') {
        word_right();
        return;
    }
    if (text_equal(escape_buf, "1") && final == '~') {
        cursor_home();
        return;
    }
    if (text_equal(escape_buf, "7") && final == '~') {
        cursor_home();
        return;
    }
    if (text_equal(escape_buf, "4") && final == '~') {
        cursor_end();
        return;
    }
    if (text_equal(escape_buf, "8") && final == '~') {
        cursor_end();
        return;
    }
    if (text_equal(escape_buf, "3") && final == '~') {
        delete_at_cursor();
        return;
    }
    if (text_equal(escape_buf, "2") && final == '~') {
        insert_mode = !insert_mode;
        return;
    }

    switch (final) {
    case 'A':
        history_prev();
        break;
    case 'B':
        history_next();
        break;
    case 'C':
        if (edit_pos < edit_len) {
            cursor_right(1);
            edit_pos++;
        }
        break;
    case 'D':
        if (edit_pos != 0) {
            cursor_left(1);
            edit_pos--;
        }
        break;
    case 'H':
        cursor_home();
        break;
    case 'F':
        cursor_end();
        break;
    default:
        break;
    }
}

static void handle_escape(char c)
{
    if (escape_state == 1u) {
        if (c == '[') {
            escape_state = 2u;
            escape_len = 0;
        } else if (c == 'O') {
            escape_state = 3u;
            escape_len = 0;
        } else {
            escape_state = 0;
        }
        return;
    }

    if (escape_state == 3u) {
        escape_state = 0;
        finish_escape(c);
        return;
    }

    if (c >= 0x40 && c <= 0x7e) {
        escape_state = 0;
        finish_escape(c);
        return;
    }
    if (escape_len < sizeof(escape_buf) - 1u)
        escape_buf[escape_len++] = c;
    escape_buf[escape_len] = '\0';
}

void tty_init(void)
{
    edit_len = 0;
    edit_pos = 0;
    insert_mode = 1;
    edit_prompt_len = 0;

    history_count = 0;
    history_start = 0;
    history_pos = -1;
    history_draft_len = 0;
    kill_len = 0;
    escape_state = 0;
    escape_len = 0;

    head = 0;
    tail = 0;
    interrupted = 0;
    eof_pending = 0;

    console_prefix_len = 0;
    console_escape = 0;
    console_session = 0;
    console_fg_pgrp = 0;
    console_owner_pgrp = 0;
}

int tty_claim_controlling(u32 sid, u32 pgid)
{
    if (sid == 0 || pgid == 0 || console_session != 0)
        return -1;
    console_session = sid;
    console_fg_pgrp = pgid;
    console_owner_pgrp = pgid;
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

void tty_input(char c)
{
    if (escape_state != 0u) {
        handle_escape(c);
        return;
    }

    if (c == 0x1b) {
        escape_state = 1u;
        escape_len = 0;
        return;
    }

    if (c == '\r' || c == '\n') {
        accept_line();
        return;
    }
    if (c == 0x7f || c == 0x08) {
        backspace();
        return;
    }
    if (c == 0x03) {
        handle_ctrl_c();
        return;
    }
    if (c == 0x04) {
        handle_ctrl_d();
        return;
    }
    if (c == 0x1a) {
        handle_ctrl_z();
        return;
    }
    if (c == 0x01) {
        cursor_home();
        return;
    }
    if (c == 0x02) {
        if (edit_pos != 0) {
            cursor_left(1);
            edit_pos--;
        }
        return;
    }
    if (c == 0x05) {
        cursor_end();
        return;
    }
    if (c == 0x06) {
        if (edit_pos < edit_len) {
            cursor_right(1);
            edit_pos++;
        }
        return;
    }
    if (c == 0x0b) {
        kill_to_end();
        return;
    }
    if (c == 0x0c) {
        handle_ctrl_l();
        return;
    }
    if (c == 0x0e) {
        history_next();
        return;
    }
    if (c == 0x10) {
        history_prev();
        return;
    }
    if (c == 0x15) {
        kill_to_start();
        return;
    }
    if (c == 0x17) {
        kill_word();
        return;
    }
    if (c == 0x19) {
        yank();
        return;
    }

    if (c == 0x09) {
        /* 没有命令/路径补全，Tab 只响铃，不插入空格。 */
        beep();
        return;
    }

    if (c < 0x20 || c > 0x7e)
        return;
    insert_char(c);
}

int tty_read_line(char *buf, u32 cap)
{
    u32 i;

    if (buf == 0 || cap == 0)
        return -1;

    /*
     * prompt 已经由 shell 写在控制台上；这里只取最后一行的可见文本。
     * 每个 read 开始时重新取，避免把上一条命令的输出当成 prompt。
     */
    edit_prompt_len = console_prefix_len;
    if (edit_prompt_len >= TTY_PROMPT_MAX)
        edit_prompt_len = TTY_PROMPT_MAX - 1u;
    for (i = 0; i < edit_prompt_len; i++)
        edit_prompt[i] = console_prefix[i];
    edit_prompt[edit_prompt_len] = '\0';

    for (;;) {
        if (eof_pending) {
            eof_pending = 0;
            edit_len = 0;
            edit_pos = 0;
            history_pos = -1;
            return 0;
        }
        if (interrupted) {
            interrupted = 0;
            edit_len = 0;
            edit_pos = 0;
            history_pos = -1;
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
