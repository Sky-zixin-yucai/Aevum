#include "tty.h"

#include <string.h>

#include "drivers/uart.h"
#include "process.h"
#include "sched.h"

#define TTY_LINE_MAX 512u
#define TTY_QUEUE_LINES 4u
#define TTY_HISTORY_LINES 32u
#define TTY_PROMPT_MAX 128u
#define TTY_RAW_MAX 512u

/*
 * 行规程按 Linux canonical tty + readline 的常用按键工作：
 * termios 控制 canonical/raw、回显、信号字符和输入转换；canonical 下
 * 内核负责光标、UTF-8、历史和 Ctrl 组合键，用户态 read(2) 仍看到整行。
 */
static struct termios tty_term;
/* 控制台只有一个，事件等待的对象身份就用这个静态地址。 */
static u32 tty_wait_tag;
static struct winsize tty_win = {24u, 80u, 0u, 0u};

static char edit_buf[TTY_LINE_MAX];
static u32 edit_len;
static u32 edit_pos;
static int insert_mode = 1;
static int literal_next;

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
static volatile u32 line_offsets[TTY_QUEUE_LINES];
static volatile u32 head;
static volatile u32 tail;
static volatile int interrupted;
static volatile int eof_pending;

static volatile u8 raw_buf[TTY_RAW_MAX];
static volatile u32 raw_head;
static volatile u32 raw_tail;
static volatile u32 raw_count;
static u8 flow_stopped;
static u8 ixoff_stopped;
static u8 xcase_escape;

/* TCOOFF 暂停输出时暂存已处理的字节，TCOON 按原顺序补发。 */
#define TTY_OUT_HOLD_MAX 4096u
static char out_hold[TTY_OUT_HOLD_MAX];
static u32 out_hold_head;
static u32 out_hold_tail;
static u32 out_hold_count;
static u8 output_stopped;

/* 输出列用于 ONOCR/ONLRET；ANSI 序列不占列。 */
static u32 out_col;
static u8 out_has_col;

static u8 utf8_pending[4];
static u32 utf8_pending_len;
static u32 utf8_need;

/*
 * 控制台已经输出的最后一行。shell 先写 prompt 再 read，行规程用这段
 * 文本重画光标，不要求用户态额外注册 prompt，也不引入私有 ioctl。
 */
static char console_prefix[TTY_PROMPT_MAX];
static u32 console_prefix_len;
static u8 console_escape;
static char output_prev;

static u32 console_session;
static u32 console_fg_pgrp;
static u32 console_owner_pgrp;
static u8 tty_exclusive;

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

static void input_beep(void)
{
    if ((tty_term.c_iflag & IMAXBEL) != 0u)
        beep();
}

static u32 input_pending(void)
{
    if ((tty_term.c_lflag & ICANON) == 0u)
        return raw_count;
    return edit_len;
}

/*
 * IXOFF：输入缓冲接近满时向终端发 VSTOP，腾出空间后发 VSTART。
 * 只在本端是接收方时使用，和 IXON 的发送方向互不干扰。
 */
static void ixoff_update(void)
{
    u32 used;
    u32 limit;

    if ((tty_term.c_iflag & IXOFF) == 0u) {
        ixoff_stopped = 0;
        return;
    }
    used = input_pending();
    limit = (tty_term.c_lflag & ICANON) != 0u ? TTY_LINE_MAX : TTY_RAW_MAX;
    if (!ixoff_stopped && used + 16u >= limit) {
        out_char((char)tty_term.c_cc[VSTOP]);
        ixoff_stopped = 1;
    } else if (ixoff_stopped && used <= limit / 4u) {
        out_char((char)tty_term.c_cc[VSTART]);
        ixoff_stopped = 0;
    }
}

static u32 text_len(const char *s)
{
    u32 n = 0;

    while (s[n] != '\0')
        n++;
    return n;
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

static int utf8_decode(const char *s, u32 len, u32 *out)
{
    u8 c;
    u32 cp;
    u32 need;
    u32 i;

    if (s == 0 || len == 0 || out == 0)
        return 0;
    c = (u8)s[0];
    if (c < 0x80u) {
        *out = c;
        return 1;
    }
    if (c >= 0xC2u && c <= 0xDFu) {
        need = 2u;
        cp = c & 0x1Fu;
    } else if (c >= 0xE0u && c <= 0xEFu) {
        need = 3u;
        cp = c & 0x0Fu;
    } else if (c >= 0xF0u && c <= 0xF4u) {
        need = 4u;
        cp = c & 0x07u;
    } else {
        return 0;
    }
    if (len < need)
        return 0;
    for (i = 1; i < need; i++) {
        u8 t = (u8)s[i];

        if ((t & 0xC0u) != 0x80u)
            return 0;
        cp = (cp << 6) | (t & 0x3Fu);
    }
    if ((need == 3u && (cp < 0x800u || cp > 0xFFFFu)) ||
        (need == 4u && (cp < 0x10000u || cp > 0x10FFFFu)) ||
        (cp >= 0xD800u && cp <= 0xDFFFu))
        return 0;
    *out = cp;
    return (int)need;
}

static u32 utf8_next_pos(const char *s, u32 len, u32 pos)
{
    u32 cp;
    int n;

    if (pos >= len)
        return len;
    n = utf8_decode(s + pos, len - pos, &cp);
    if (n <= 0)
        return pos + 1u;
    return pos + (u32)n;
}

static u32 utf8_prev_pos(const char *s, u32 len, u32 pos)
{
    u32 start;

    if (pos == 0 || pos > len)
        return 0;
    start = pos - 1u;
    while (start != 0 && ((u8)s[start] & 0xC0u) == 0x80u)
        start--;
    while (start < pos && utf8_next_pos(s, len, start) <= pos) {
        u32 next = utf8_next_pos(s, len, start);

        if (next == pos)
            return start;
        if (next <= start || next > pos)
            break;
        start = next;
    }
    return pos - 1u;
}

static int utf8_is_zero_width(u32 cp)
{
    return (cp >= 0x0300u && cp <= 0x036Fu) ||
           (cp >= 0x0483u && cp <= 0x0489u) ||
           (cp >= 0x0591u && cp <= 0x05BDu) ||
           (cp >= 0x0610u && cp <= 0x061Au) ||
           (cp >= 0x064Bu && cp <= 0x065Fu) ||
           (cp >= 0x1AB0u && cp <= 0x1AFFu) ||
           (cp >= 0x1DC0u && cp <= 0x1DFFu) ||
           (cp >= 0x20D0u && cp <= 0x20FFu) ||
           (cp >= 0xFE00u && cp <= 0xFE0Fu) ||
           (cp >= 0xFE20u && cp <= 0xFE2Fu) ||
           (cp >= 0xE0100u && cp <= 0xE01EFu) ||
           (cp >= 0x200Bu && cp <= 0x200Fu) ||
           cp == 0xFEFFu;
}

static int utf8_is_wide(u32 cp)
{
    return (cp >= 0x1100u && cp <= 0x115Fu) ||
           cp == 0x2329u || cp == 0x232Au ||
           (cp >= 0x2E80u && cp <= 0xA4CFu && cp != 0x303Fu) ||
           (cp >= 0xAC00u && cp <= 0xD7A3u) ||
           (cp >= 0xF900u && cp <= 0xFAFFu) ||
           (cp >= 0xFE10u && cp <= 0xFE19u) ||
           (cp >= 0xFE30u && cp <= 0xFE6Fu) ||
           (cp >= 0xFF00u && cp <= 0xFF60u) ||
           (cp >= 0xFFE0u && cp <= 0xFFE6u) ||
           (cp >= 0x1F300u && cp <= 0x1F64Fu) ||
           (cp >= 0x1F900u && cp <= 0x1F9FFu) ||
           (cp >= 0x20000u && cp <= 0x3FFFDu);
}

static u32 utf8_width(u32 cp)
{
    if (cp < 0x20u || cp == 0x7Fu)
        return 2u;
    if (cp >= 0x80u && cp < 0xA0u)
        return 2u;
    if (utf8_is_zero_width(cp))
        return 0;
    return utf8_is_wide(cp) ? 2u : 1u;
}

static u32 text_width(const char *s, u32 len)
{
    u32 i = 0;
    u32 width = 0;

    while (i < len) {
        u32 cp;
        int n = utf8_decode(s + i, len - i, &cp);

        if (n <= 0) {
            width++;
            i++;
        } else {
            width += utf8_width(cp);
            i += (u32)n;
        }
    }
    return width;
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

static void emit_tracked(char c)
{
    out_char(c);
    track_console(c);
}

static void out_col_advance(char c)
{
    if (c == '\r') {
        out_col = 0;
        out_has_col = 1;
    } else if (c == '\n') {
        if ((tty_term.c_oflag & ONLRET) != 0u) {
            out_col = 0;
            out_has_col = 1;
        }
    } else if (c == '\b') {
        if (out_col != 0)
            out_col--;
    } else if (c == '\t') {
        out_col = (out_col + 8u) & ~7u;
        out_has_col = 1;
    } else if ((u8)c >= 0x20u && (u8)c != 0x7Fu) {
        out_col++;
        out_has_col = 1;
    }
}

static void tty_output_char(char c);

static void out_hold_clear(void)
{
    out_hold_head = 0;
    out_hold_tail = 0;
    out_hold_count = 0;
}

static void out_hold_push(char c)
{
    if (out_hold_count >= TTY_OUT_HOLD_MAX)
        return;
    out_hold[out_hold_tail] = c;
    out_hold_tail = (out_hold_tail + 1u) % TTY_OUT_HOLD_MAX;
    out_hold_count++;
}

static void out_hold_flush(void)
{
    while (out_hold_count != 0) {
        char c = out_hold[out_hold_head];

        out_hold_head = (out_hold_head + 1u) % TTY_OUT_HOLD_MAX;
        out_hold_count--;
        tty_output_char(c);
    }
}

static void tty_output_char(char c)
{
    if ((tty_term.c_lflag & FLUSHO) != 0u)
        return;
    if (output_stopped) {
        out_hold_push(c);
        return;
    }
    if ((tty_term.c_oflag & OPOST) == 0u) {
        emit_tracked(c);
        out_col_advance(c);
        output_prev = c;
        return;
    }
    if (c == '\r' && (tty_term.c_oflag & OCRNL) != 0u)
        c = '\n';
    if (c == '\r' && (tty_term.c_oflag & ONOCR) != 0u &&
        out_has_col && out_col == 0u)
        return;
    if (c == '\n' && (tty_term.c_oflag & ONLCR) != 0u &&
        output_prev != '\r') {
        emit_tracked('\r');
        out_col = 0;
        out_has_col = 1;
    }
    if ((tty_term.c_oflag & OLCUC) != 0u && c >= 'a' && c <= 'z')
        c = (char)(c - 'a' + 'A');
    if ((tty_term.c_lflag & XCASE) != 0u && c >= 'a' && c <= 'z') {
        emit_tracked('\\');
        out_col_advance('\\');
        c = (char)(c - 'a' + 'A');
    }
    emit_tracked(c);
    out_col_advance(c);
    output_prev = c;

    if ((tty_term.c_oflag & OFILL) != 0u && (c == '\n' || c == '\t')) {
        char pad = (tty_term.c_oflag & OFDEL) != 0u ? (char)0x7F : '\0';
        u32 i;

        /* 115200 8N1 下给出足够的字符间填充；NUL 不显示。 */
        for (i = 0; i < 4u; i++)
            emit_tracked(pad);
    }
}

void tty_write(const char *buf, u32 len)
{
    u32 i;

    if (buf == 0)
        return;
    for (i = 0; i < len; i++)
        tty_output_char(buf[i]);
}

static void echo_char(char c)
{
    if ((tty_term.c_lflag & ECHO) == 0u)
        return;
    if ((u8)c < 0x20u || (u8)c == 0x7Fu) {
        if ((tty_term.c_lflag & ECHOCTL) != 0u) {
            out_char('^');
            out_char(c == 0x7F ? '?' : (char)(c + 0x40));
        }
        return;
    }
    out_char(c);
}

static void out_visible(const char *s, u32 len)
{
    u32 i = 0;

    while (i < len) {
        u32 cp;
        int n = utf8_decode(s + i, len - i, &cp);

        if (n <= 0) {
            out_char(s[i]);
            i++;
        } else if (cp < 0x20u || cp == 0x7Fu) {
            out_char('^');
            out_char(cp == 0x7Fu ? '?' : (char)(cp + 0x40u));
            i += (u32)n;
        } else {
            out_n(s + i, (u32)n);
            i += (u32)n;
        }
    }
}

static void redraw_line(void)
{
    u32 cols;
    u32 prompt_cols;
    u32 line_cols;
    u32 pos_cols;
    u32 avail;
    u32 start = 0;
    u32 start_col = 0;
    u32 end;
    u32 end_col;
    u32 cursor_after;
    u32 desired;
    int left;
    int right;

    if ((tty_term.c_lflag & ECHO) == 0u)
        return;

    cols = tty_win.ws_col != 0u ? tty_win.ws_col : 80u;
    prompt_cols = text_width(edit_prompt, edit_prompt_len);
    line_cols = text_width(edit_buf, edit_len);
    pos_cols = text_width(edit_buf, edit_pos);

    out_str("\r\033[2K");
    out_n(edit_prompt, edit_prompt_len);
    if (prompt_cols + line_cols <= cols) {
        out_visible(edit_buf, edit_len);
        if (line_cols > pos_cols)
            cursor_left(line_cols - pos_cols);
        return;
    }

    avail = cols > prompt_cols + 2u ? cols - prompt_cols - 2u : 1u;
    while (start < edit_pos) {
        u32 next = utf8_next_pos(edit_buf, edit_len, start);
        u32 cp;
        u32 w;

        if (next <= start)
            break;
        if (pos_cols - start_col <= avail)
            break;
        if (utf8_decode(edit_buf + start, edit_len - start, &cp) <= 0)
            w = 1;
        else
            w = utf8_width(cp);
        start = next;
        start_col += w;
    }

    end = start;
    end_col = start_col;
    while (end < edit_len) {
        u32 next = utf8_next_pos(edit_buf, edit_len, end);
        u32 cp;
        u32 w;

        if (next <= end)
            break;
        if (utf8_decode(edit_buf + end, edit_len - end, &cp) <= 0)
            w = 1;
        else
            w = utf8_width(cp);
        if (end_col + w - start_col > avail)
            break;
        end = next;
        end_col += w;
    }

    left = start != 0;
    right = end < edit_len;
    if (left)
        out_char('<');
    out_visible(edit_buf + start, end - start);
    if (right)
        out_char('>');

    cursor_after = (left ? 1u : 0u) + (end_col - start_col) +
                   (right ? 1u : 0u);
    desired = (left ? 1u : 0u) + (pos_cols - start_col);
    if (cursor_after > desired)
        cursor_left(cursor_after - desired);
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
                         text_len(history_at((u32)history_pos)));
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
                             text_len(history_at((u32)history_pos)));
        return;
    }
    history_pos = -1;
    history_copy_to_edit(history_draft, history_draft_len);
}

static void insert_bytes(const char *bytes, u32 len)
{
    u32 old_end = edit_pos;
    u32 old_len = 0;
    u32 add = len;

    if (len == 0 || edit_len + len >= TTY_LINE_MAX) {
        input_beep();
        return;
    }
    if (!insert_mode && edit_pos < edit_len) {
        old_end = utf8_next_pos(edit_buf, edit_len, edit_pos);
        old_len = old_end - edit_pos;
    }

    if (edit_len - old_len + add >= TTY_LINE_MAX) {
        input_beep();
        return;
    }
    memmove(edit_buf + edit_pos + add, edit_buf + old_end,
            edit_len - old_end);
    memmove(edit_buf + edit_pos, bytes, add);
    edit_len = edit_len - old_len + add;
    edit_pos += add;
    redraw_line();
}

static void insert_tab(void)
{
    char spaces[8];
    const char *prompt = edit_prompt;
    u32 prompt_len = edit_prompt_len;
    u32 col;
    u32 count;
    u32 i;

    if (prompt_len == 0) {
        prompt = console_prefix;
        prompt_len = console_prefix_len;
    }
    col = text_width(prompt, prompt_len) + text_width(edit_buf, edit_pos);
    count = 8u - (col % 8u);
    for (i = 0; i < count; i++)
        spaces[i] = ' ';
    insert_bytes(spaces, count);
}

static void insert_ascii(char c)
{
    insert_bytes(&c, 1);
}

/*
 * ERASE 的回显由 ECHOE/ECHOPRT 控制。行尾删除用退格+空格覆盖，
 * 行中删除继续整行重画，避免把后面的字符留在错误列。
 */
static void erase_echo(u32 start, u32 end)
{
    u32 width;
    u32 i;

    if ((tty_term.c_lflag & ECHO) == 0u ||
        (tty_term.c_lflag & ECHOE) == 0u)
        return;
    width = text_width(edit_buf + start, end - start);
    if ((tty_term.c_lflag & ECHOPRT) != 0u) {
        for (i = 0; i < width; i++)
            out_char('\b');
        out_char('\\');
        out_visible(edit_buf + start, end - start);
        out_char('/');
        return;
    }
    if (end != edit_len)
        return;
    for (i = 0; i < width; i++)
        out_char('\b');
    for (i = 0; i < width; i++)
        out_char(' ');
    for (i = 0; i < width; i++)
        out_char('\b');
}

static void backspace(void)
{
    u32 start;
    u32 old_pos = edit_pos;
    int was_end = edit_pos == edit_len;

    if (edit_pos == 0) {
        beep();
        return;
    }
    start = utf8_prev_pos(edit_buf, edit_len, edit_pos);
    erase_echo(start, old_pos);
    memmove(edit_buf + start, edit_buf + edit_pos, edit_len - edit_pos);
    edit_len -= edit_pos - start;
    edit_pos = start;
    if ((tty_term.c_lflag & ECHOE) == 0u ||
        (tty_term.c_lflag & ECHOPRT) != 0u || !was_end)
        redraw_line();
}

static void delete_at_cursor(void)
{
    u32 end;

    if (edit_pos >= edit_len) {
        beep();
        return;
    }
    end = utf8_next_pos(edit_buf, edit_len, edit_pos);
    memmove(edit_buf + edit_pos, edit_buf + end, edit_len - end);
    edit_len -= end - edit_pos;
    redraw_line();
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
    redraw_line();
}

static void kill_to_start(void)
{
    if (edit_pos == 0) {
        beep();
        return;
    }
    if ((tty_term.c_lflag & ECHOK) != 0u &&
        (tty_term.c_lflag & ECHOKE) == 0u &&
        (tty_term.c_lflag & ECHO) != 0u)
        out_str("\r\n");
    kill_range(0, edit_pos);
}

static void kill_word(void)
{
    u32 start = edit_pos;

    while (start != 0) {
        u32 prev = utf8_prev_pos(edit_buf, edit_len, start);
        u32 cp;

        if (utf8_decode(edit_buf + prev, edit_len - prev, &cp) <= 0 ||
            (cp != ' ' && cp != '\t'))
            break;
        start = prev;
    }
    while (start != 0) {
        u32 prev = utf8_prev_pos(edit_buf, edit_len, start);
        u32 cp;

        if (utf8_decode(edit_buf + prev, edit_len - prev, &cp) <= 0 ||
            cp == ' ' || cp == '\t')
            break;
        start = prev;
    }
    if (start == edit_pos) {
        beep();
        return;
    }
    kill_range(start, edit_pos);
}

static void yank(void)
{
    if (kill_len == 0) {
        beep();
        return;
    }
    insert_bytes(kill_buf, kill_len);
}

static void word_left(void)
{
    u32 pos = edit_pos;

    while (pos != 0) {
        u32 prev = utf8_prev_pos(edit_buf, edit_len, pos);
        u32 cp;

        if (utf8_decode(edit_buf + prev, edit_len - prev, &cp) <= 0 ||
            cp != ' ')
            break;
        pos = prev;
    }
    while (pos != 0) {
        u32 prev = utf8_prev_pos(edit_buf, edit_len, pos);
        u32 cp;

        if (utf8_decode(edit_buf + prev, edit_len - prev, &cp) <= 0 ||
            cp == ' ')
            break;
        pos = prev;
    }
    edit_pos = pos;
    redraw_line();
}

static void word_right(void)
{
    u32 pos = edit_pos;

    while (pos < edit_len) {
        u32 cp;

        if (utf8_decode(edit_buf + pos, edit_len - pos, &cp) <= 0)
            break;
        if (cp != ' ')
            break;
        pos = utf8_next_pos(edit_buf, edit_len, pos);
    }
    while (pos < edit_len) {
        u32 cp;
        u32 next;

        if (utf8_decode(edit_buf + pos, edit_len - pos, &cp) <= 0)
            break;
        if (cp == ' ')
            break;
        next = utf8_next_pos(edit_buf, edit_len, pos);
        if (next <= pos)
            break;
        pos = next;
    }
    edit_pos = pos;
    redraw_line();
}

static void cursor_home(void)
{
    edit_pos = 0;
    redraw_line();
}

static void cursor_end(void)
{
    edit_pos = edit_len;
    redraw_line();
}

static void cursor_left_one(void)
{
    if (edit_pos != 0) {
        edit_pos = utf8_prev_pos(edit_buf, edit_len, edit_pos);
        redraw_line();
    }
}

static void cursor_right_one(void)
{
    if (edit_pos < edit_len) {
        edit_pos = utf8_next_pos(edit_buf, edit_len, edit_pos);
        redraw_line();
    }
}

static void queue_line(int terminate)
{
    u32 next = (tail + 1u) % TTY_QUEUE_LINES;
    u32 i;

    if (next == head) {
        input_beep();
        return;
    }

    for (i = 0; i < edit_len; i++)
        lines[tail][i] = edit_buf[i];
    /*
     * Enter/VEOL 把行终止符交给调用者；VEOF 在非空行上提交剩余内容，
     * 但不伪造换行，调用者会收到一个没有 '\n' 的短记录。
     */
    line_lens[tail] = edit_len;
    if (terminate) {
        lines[tail][edit_len] = '\n';
        line_lens[tail] = edit_len + 1u;
    }
    line_offsets[tail] = 0;
    tail = next;
}

static void queue_eof(void)
{
    eof_pending = 1;
}

static void reset_edit(void)
{
    edit_len = 0;
    edit_pos = 0;
    history_pos = -1;
    literal_next = 0;
    xcase_escape = 0;
    utf8_pending_len = 0;
    utf8_need = 0;
}

static void flush_input(void)
{
    head = tail;
    raw_head = raw_tail = raw_count = 0;
    eof_pending = 0;
    reset_edit();
}

static void accept_line(int terminate)
{
    if (terminate && (tty_term.c_lflag & (ECHO | ECHONL)) != 0u)
        out_str("\r\n");
    /* 新行开始，旧 prompt 不再属于控制台最后一行。 */
    console_prefix_len = 0;
    queue_line(terminate);
    history_add(edit_buf, edit_len);
    reset_edit();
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

static void control_signal(u32 sig, char c, int newline)
{
    if ((tty_term.c_lflag & NOFLSH) == 0u)
        flush_input();
    if ((tty_term.c_lflag & ECHO) != 0u &&
        (tty_term.c_lflag & ECHOCTL) != 0u) {
        out_char('^');
        out_char(c == 0x7F ? '?' : (char)(c + 0x40));
    }
    if (newline)
        out_str("\r\n");
    console_prefix_len = 0;

    if (sig == FORTUNA_SIGTSTP) {
        if (console_owner_pgrp != 0 && console_fg_pgrp == console_owner_pgrp)
            return;
        signal_foreground(FORTUNA_SIGTSTP);
        return;
    }

    if (console_fg_pgrp == 0 || console_fg_pgrp == console_owner_pgrp) {
        interrupted = 1;
        return;
    }
    signal_foreground(sig);
}

static void handle_ctrl_d(void)
{
    if (edit_len == 0) {
        queue_eof();
        return;
    }
    accept_line(0);
}

static void handle_ctrl_l(void)
{
    out_str("\033[2J\033[H");
    redraw_line();
}

static void handle_escape_final(char final)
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
        cursor_right_one();
        break;
    case 'D':
        cursor_left_one();
        break;
    case 'H':
        cursor_home();
        break;
    case 'F':
        cursor_end();
        break;
    case 'b':
        word_left();
        break;
    case 'f':
        word_right();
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
            handle_escape_final(c);
        }
        return;
    }

    if (escape_state == 3u) {
        escape_state = 0;
        handle_escape_final(c);
        return;
    }

    if (c >= 0x40 && c <= 0x7e) {
        escape_state = 0;
        handle_escape_final(c);
        return;
    }
    if (escape_len < sizeof(escape_buf) - 1u)
        escape_buf[escape_len++] = c;
    escape_buf[escape_len] = '\0';
}

static void utf8_reset(void)
{
    utf8_pending_len = 0;
    utf8_need = 0;
}

static int utf8_pending_valid(void)
{
    u32 cp;

    if (utf8_pending_len != utf8_need || utf8_need == 0)
        return 0;
    return utf8_decode((const char *)utf8_pending, utf8_pending_len, &cp) > 0;
}

static void utf8_feed(u8 c)
{
    if (utf8_need == 0) {
        if (c >= 0xC2u && c <= 0xDFu)
            utf8_need = 2u;
        else if (c >= 0xE0u && c <= 0xEFu)
            utf8_need = 3u;
        else if (c >= 0xF0u && c <= 0xF4u)
            utf8_need = 4u;
        else {
            beep();
            return;
        }
        utf8_pending[0] = c;
        utf8_pending_len = 1;
        return;
    }
    if ((c & 0xC0u) != 0x80u) {
        utf8_reset();
        beep();
        if (c >= 0x20u)
            utf8_feed(c);
        return;
    }
    utf8_pending[utf8_pending_len++] = c;
    if (utf8_pending_len == utf8_need) {
        if (utf8_pending_valid())
            insert_bytes((const char *)utf8_pending, utf8_pending_len);
        else
            beep();
        utf8_reset();
    }
}

static void raw_push(u8 c)
{
    if (raw_count >= TTY_RAW_MAX) {
        input_beep();
        return;
    }
    raw_buf[raw_tail] = c;
    raw_tail = (raw_tail + 1u) % TTY_RAW_MAX;
    raw_count++;
}

static int input_translate(char *pc)
{
    u8 c = (u8)*pc;

    if ((tty_term.c_iflag & ISTRIP) != 0u)
        c &= 0x7Fu;
    if (c == '\r' && (tty_term.c_iflag & IGNCR) != 0u)
        return 0;
    if (c == '\r' && (tty_term.c_iflag & ICRNL) != 0u)
        c = '\n';
    else if (c == '\n' && (tty_term.c_iflag & INLCR) != 0u)
        c = '\r';
    if ((tty_term.c_iflag & IUCLC) != 0u && c >= 'A' && c <= 'Z')
        c = (u8)(c - 'A' + 'a');
    *pc = (char)c;
    return 1;
}

static void raw_input(char c)
{
    if (!input_translate(&c))
        return;
    if ((tty_term.c_lflag & ISIG) != 0u) {
        if (c == (char)tty_term.c_cc[VINTR] && tty_term.c_cc[VINTR] != 0u) {
            control_signal(FORTUNA_SIGINT, c, 1);
            return;
        }
        if (c == (char)tty_term.c_cc[VQUIT] && tty_term.c_cc[VQUIT] != 0u) {
            control_signal(FORTUNA_SIGQUIT, c, 1);
            return;
        }
        if (c == (char)tty_term.c_cc[VSUSP] && tty_term.c_cc[VSUSP] != 0u) {
            control_signal(FORTUNA_SIGTSTP, c, 0);
            return;
        }
    }
    if ((tty_term.c_lflag & ECHO) != 0u)
        echo_char(c);
    raw_push((u8)c);
}

static void canonical_input(char c)
{
    if (!input_translate(&c))
        return;

    /*
     * XCASE 是只支持大写的终端约定：小写字符前必须加反斜杠。
     * 这里保持 Linux 的输入侧行为，不把反斜杠本身送进行缓冲。
     */
    if ((tty_term.c_lflag & XCASE) != 0u) {
        if (xcase_escape) {
            xcase_escape = 0;
        } else if (c == '\\') {
            xcase_escape = 1;
            return;
        } else if (c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        }
    }

    if ((tty_term.c_lflag & ISIG) != 0u) {
        if (c == (char)tty_term.c_cc[VINTR] && tty_term.c_cc[VINTR] != 0u) {
            control_signal(FORTUNA_SIGINT, c, 1);
            return;
        }
        if (c == (char)tty_term.c_cc[VQUIT] && tty_term.c_cc[VQUIT] != 0u) {
            control_signal(FORTUNA_SIGQUIT, c, 1);
            return;
        }
        if (c == (char)tty_term.c_cc[VSUSP] && tty_term.c_cc[VSUSP] != 0u) {
            control_signal(FORTUNA_SIGTSTP, c, 0);
            return;
        }
    }

    if ((tty_term.c_lflag & IEXTEN) != 0u) {
        if (c == (char)tty_term.c_cc[VLNEXT] && tty_term.c_cc[VLNEXT] != 0u) {
            literal_next = 1;
            return;
        }
        if (c == (char)tty_term.c_cc[VREPRINT] &&
            tty_term.c_cc[VREPRINT] != 0u) {
            redraw_line();
            return;
        }
        if (c == (char)tty_term.c_cc[VDISCARD] &&
            tty_term.c_cc[VDISCARD] != 0u) {
            tty_term.c_lflag ^= FLUSHO;
            return;
        }
        if (c == (char)tty_term.c_cc[VWERASE] &&
            tty_term.c_cc[VWERASE] != 0u) {
            kill_word();
            return;
        }
    }

    if (c == (char)tty_term.c_cc[VEOF] && tty_term.c_cc[VEOF] != 0u) {
        handle_ctrl_d();
        return;
    }
    if (c == (char)tty_term.c_cc[VERASE] && tty_term.c_cc[VERASE] != 0u) {
        backspace();
        return;
    }
    if (c == 0x08) {
        backspace();
        return;
    }
    if (c == (char)tty_term.c_cc[VKILL] && tty_term.c_cc[VKILL] != 0u) {
        kill_to_start();
        return;
    }
    if ((c == (char)tty_term.c_cc[VEOL] && tty_term.c_cc[VEOL] != 0u) ||
        (c == (char)tty_term.c_cc[VEOL2] && tty_term.c_cc[VEOL2] != 0u) ||
        c == '\r' || c == '\n') {
        accept_line(1);
        return;
    }

    if (c == 0x01) {
        cursor_home();
        return;
    }
    if (c == 0x02) {
        cursor_left_one();
        return;
    }
    if (c == 0x05) {
        cursor_end();
        return;
    }
    if (c == 0x06) {
        cursor_right_one();
        return;
    }
    if (c == 0x0B) {
        kill_to_end();
        return;
    }
    if (c == 0x0C) {
        handle_ctrl_l();
        return;
    }
    if (c == 0x0E) {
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
        insert_tab();
        return;
    }

    if ((u8)c < 0x20u || (u8)c == 0x7Fu)
        return;
    if ((u8)c < 0x80u) {
        insert_ascii(c);
    } else if ((tty_term.c_iflag & IUTF8) != 0u) {
        utf8_feed((u8)c);
    } else {
        insert_bytes(&c, 1);
    }
}

static void tty_input_inner(char c)
{
    if (flow_stopped) {
        if ((tty_term.c_iflag & IXON) != 0u &&
            c == (char)tty_term.c_cc[VSTART]) {
            flow_stopped = 0;
            return;
        }
        if ((tty_term.c_iflag & IXON) != 0u &&
            (tty_term.c_iflag & IXANY) != 0u &&
            c != (char)tty_term.c_cc[VSTOP])
            flow_stopped = 0;
        else
            return;
    }
    if ((tty_term.c_iflag & IXON) != 0u &&
        c == (char)tty_term.c_cc[VSTOP] && tty_term.c_cc[VSTOP] != 0u) {
        flow_stopped = 1;
        return;
    }

    if ((tty_term.c_lflag & ICANON) == 0u) {
        raw_input(c);
        return;
    }

    if (escape_state != 0u) {
        handle_escape(c);
        return;
    }
    if (c == 0x1b) {
        escape_state = 1u;
        escape_len = 0;
        return;
    }
    if (literal_next) {
        literal_next = 0;
        insert_bytes(&c, 1);
        return;
    }
    canonical_input(c);
}

void tty_input(char c)
{
    tty_input_inner(c);
    ixoff_update();
    /* 有字符进来就叫醒等控制台的读者；没人在等时扫表开销可忽略。 */
    (void)sched_wake_waiters(SCHED_WAIT_TTY_READ, &tty_wait_tag);
}

/*
 * UART 收到 break：Linux 的 IGNBRK/BRKINT/PARMRK 语义。
 * 没有 BRKINT 时按 NUL 送入行缓冲；PARMRK 时用 FF 00 00 标记。
 */
void tty_break(void)
{
    static const char parmrk[] = { (char)0xFF, 0, 0 };

    if ((tty_term.c_iflag & IGNBRK) != 0u)
        return;
    if ((tty_term.c_iflag & BRKINT) != 0u) {
        if ((tty_term.c_lflag & NOFLSH) == 0u)
            flush_input();
        if ((tty_term.c_lflag & ISIG) != 0u) {
            if (console_fg_pgrp == 0 ||
                console_fg_pgrp == console_owner_pgrp)
                interrupted = 1;
            else
                signal_foreground(FORTUNA_SIGINT);
        }
        return;
    }

    if ((tty_term.c_lflag & ICANON) == 0u) {
        if ((tty_term.c_iflag & PARMRK) != 0u) {
            raw_push((u8)parmrk[0]);
            raw_push((u8)parmrk[1]);
            raw_push((u8)parmrk[2]);
        } else {
            raw_push(0);
        }
    } else if ((tty_term.c_iflag & PARMRK) != 0u) {
        insert_bytes(parmrk, sizeof(parmrk));
    } else {
        char zero = '\0';

        insert_bytes(&zero, 1);
    }
    ixoff_update();
    (void)sched_wake_waiters(SCHED_WAIT_TTY_READ, &tty_wait_tag);
}

static int raw_read(char *buf, u32 cap)
{
    u32 vmin = tty_term.c_cc[VMIN];
    u32 vtime = tty_term.c_cc[VTIME];
    u32 target;
    u32 start;
    u32 deadline = 0;
    int started = 0;
    u32 seen_count = 0;
    u32 count;
    u32 i;

    if (cap == 0)
        return -1;

    /*
     * Linux 语义：
     *   VMIN=0,VTIME=0  非阻塞，读走当前所有字节；
     *   VMIN>0,VTIME=0  等到 min(VMIN,cap) 字节；
     *   VMIN=0,VTIME>0  最多等 VTIME*100ms，读到至少 1 字节立即返回；
     *   VMIN>0,VTIME>0  先无限等第一字节，之后按字节间定时器等到 VMIN。
     * VTIME 的单位是 100ms，内核 tick 是 10ms。
     */
    target = vmin;
    if (target > cap)
        target = cap;
    start = sched_ticks();

    if (vmin == 0 && vtime == 0) {
        if (raw_count == 0) {
            if (interrupted) {
                interrupted = 0;
                return -1;
            }
            if (process_signal_interrupt_pending(process_current()) != 0)
                return -3;
            return 0;
        }
    } else {
        for (;;) {
            if (target != 0 && raw_count >= target)
                break;
            if (target == 0 && raw_count != 0)
                break;

            if (interrupted) {
                interrupted = 0;
                return -1;
            }
            if (process_signal_interrupt_pending(process_current()) != 0)
                return -3;

            if (vtime != 0) {
                if (vmin == 0) {
                    deadline = start + vtime * 10u;
                    started = 1;
                } else if (raw_count != 0) {
                    /*
                     * VMIN>0,VTIME>0 是字节间定时器：每来一个新字节
                     * 都从该字节到达时重新计时。
                     */
                    if (raw_count != seen_count) {
                        seen_count = raw_count;
                        started = 1;
                        deadline = sched_ticks() + vtime * 10u;
                    }
                }
                if (started && (s32)(sched_ticks() - deadline) >= 0)
                    break;
            }
            uart_poll();
            /*
             * VTIME 的定时精度是 1 拍，不能睡满兜底窗口，否则超时会晚；
             * VMIN>0 且 VTIME=0 是无限等，可以挂到事件上由输入唤醒。
             */
            if (vtime != 0)
                thread_sleep(1);
            else if (sched_block_on(process_current(), SCHED_WAIT_TTY_READ,
                                    &tty_wait_tag,
                                    SCHED_WAIT_TTY_TIMEOUT) != 0)
                thread_sleep(1);
        }
    }

    count = raw_count;
    if (count > cap)
        count = cap;
    for (i = 0; i < count; i++) {
        buf[i] = (char)raw_buf[raw_head];
        raw_head = (raw_head + 1u) % TTY_RAW_MAX;
    }
    raw_count -= count;
    ixoff_update();
    return (int)count;
}

int tty_read_line(char *buf, u32 cap)
{
    u32 i;

    if (buf == 0 || cap == 0)
        return -1;
    if ((tty_term.c_lflag & ICANON) == 0u)
        return raw_read(buf, cap);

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

    if ((tty_term.c_lflag & PENDIN) != 0u) {
        tty_term.c_lflag &= ~PENDIN;
        redraw_line();
    }

    for (;;) {
        if (head != tail) {
            u32 count = line_lens[head] - line_offsets[head];

            if (count >= cap)
                count = cap - 1u;
            for (i = 0; i < count; i++)
                buf[i] = lines[head][line_offsets[head] + i];
            buf[count] = '\0';
            line_offsets[head] += count;
            if (line_offsets[head] >= line_lens[head])
                head = (head + 1u) % TTY_QUEUE_LINES;
            ixoff_update();
            return (int)count;
        }
        if (eof_pending) {
            eof_pending = 0;
            reset_edit();
            ixoff_update();
            return 0;
        }
        if (interrupted) {
            interrupted = 0;
            reset_edit();
            return -1;
        }
        if (process_signal_interrupt_pending(process_current()) != 0)
            return -3;

        /*
         * 挂到控制台的 TTY 事件上：tty_input 每收一个字符就叫醒一次，
         * 醒来发现还没凑够一行就再睡。兜底只防输入事件丢失。
         */
        uart_poll();
        if (sched_block_on(process_current(), SCHED_WAIT_TTY_READ,
                           &tty_wait_tag, SCHED_WAIT_TTY_TIMEOUT) != 0)
            thread_sleep(1);
    }
}

static int group_in_session(u32 pgid)
{
    if (pgid == 0 || console_session == 0)
        return 0;
    return process_group_exists(pgid) &&
           process_group_in_session(pgid, console_session);
}

int tty_ioctl(struct process *p, unsigned int request, void *arg)
{
    struct termios *term;
    struct winsize *win;
    u32 pgid;

    if (arg == 0 && request != TCSBRK && request != TCXONC &&
        request != TCFLSH && request != TIOCSCTTY &&
        request != TIOCEXCL && request != TIOCNXCL)
        return -1;

    switch (request) {
    case TCGETS:
        *(struct termios *)arg = tty_term;
        return 0;
    case TCSETS:
    case TCSETSW:
    case TCSETSF:
        term = (struct termios *)arg;
        /*
         * canonical/raw 切换必须清掉另一侧遗留的队列：否则 raw 读过的
         * 字节会在切回 canonical 后消失，或旧行会被下一次 raw read 读到。
         */
        if ((term->c_lflag & ICANON) != (tty_term.c_lflag & ICANON))
            flush_input();
        tty_term = *term;
        if (request == TCSETSF) {
            flush_input();
            out_hold_clear();
        }
        return 0;
    case TCSBRK:
        /*
         * arg==0 产生一次真实 break；arg!=0 只等待输出排空。
         * UART 输出是同步的，排空在 putc 返回时已经完成。
         */
        if ((int)(long)arg == 0)
            uart_send_break();
        return 0;
    case TCXONC:
        switch ((int)(long)arg) {
        case TCOOFF:
            output_stopped = 1;
            break;
        case TCOON:
            output_stopped = 0;
            out_hold_flush();
            break;
        case TCIOFF:
            out_char((char)tty_term.c_cc[VSTOP]);
            break;
        case TCION:
            out_char((char)tty_term.c_cc[VSTART]);
            break;
        default:
            return -1;
        }
        return 0;
    case TCFLSH:
        if ((int)(long)arg == TCIFLUSH) {
            flush_input();
        } else if ((int)(long)arg == TCOFLUSH) {
            out_hold_clear();
        } else if ((int)(long)arg == TCIOFLUSH) {
            flush_input();
            out_hold_clear();
        } else {
            return -1;
        }
        return 0;
    case TIOCOUTQ:
        *(int *)arg = (int)out_hold_count;
        return 0;
    case TIOCEXCL:
        tty_exclusive = 1;
        return 0;
    case TIOCNXCL:
        tty_exclusive = 0;
        return 0;
    case TIOCGWINSZ:
        *(struct winsize *)arg = tty_win;
        return 0;
    case TIOCSWINSZ:
        win = (struct winsize *)arg;
        if (win->ws_row == 0 || win->ws_col == 0)
            return -1;
        if (win->ws_row != tty_win.ws_row || win->ws_col != tty_win.ws_col) {
            tty_win = *win;
            if (console_fg_pgrp != 0)
                signal_foreground(FORTUNA_SIGWINCH);
        } else {
            tty_win = *win;
        }
        return 0;
    case TIOCGPGRP:
        if (p == 0 || p->desc.sid != console_session)
            return -1;
        *(u32 *)arg = console_fg_pgrp;
        return 0;
    case TIOCSPGRP:
        if (p == 0 || p->desc.sid != console_session)
            return -1;
        pgid = *(u32 *)arg;
        if (!group_in_session(pgid))
            return -1;
        if (p->desc.pgid != console_fg_pgrp &&
            process_signal_handler(p, FORTUNA_SIGTTOU) != FORTUNA_SIG_IGN &&
            (process_signal_mask(p) & PROC_SIG_BIT(FORTUNA_SIGTTOU)) == 0) {
            (void)process_signal_send(p, FORTUNA_SIGTTOU);
            return -1;
        }
        console_fg_pgrp = pgid;
        return 0;
    case TIOCSCTTY:
        if (p == 0 || p->desc.sid == 0 || p->desc.pgid == 0 ||
            p->desc.pid != p->desc.sid)
            return -1;
        return tty_claim_controlling(p->desc.sid, p->desc.pgid);
    case TIOCSTI:
        if (p == 0 || p->desc.sid != console_session)
            return -1;
        tty_input(*(char *)arg);
        if ((tty_term.c_lflag & ICANON) != 0u)
            tty_term.c_lflag |= PENDIN;
        return 0;
    default:
        return -1;
    }
}

void tty_init(void)
{
    u32 i;

    tty_term.c_iflag = ICRNL | BRKINT | IXON | IMAXBEL | IUTF8;
    tty_term.c_oflag = OPOST | ONLCR;
    tty_term.c_cflag = CS8 | CREAD | HUPCL;
    tty_term.c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK |
                       ECHOCTL | ECHOKE | IEXTEN;
    tty_term.c_line = 0;
    for (i = 0; i < NCCS; i++)
        tty_term.c_cc[i] = 0;
    tty_term.c_cc[VINTR] = 3;
    tty_term.c_cc[VQUIT] = 28;
    tty_term.c_cc[VERASE] = 127;
    tty_term.c_cc[VKILL] = 21;
    tty_term.c_cc[VEOF] = 4;
    tty_term.c_cc[VMIN] = 1;
    tty_term.c_cc[VSTART] = 17;
    tty_term.c_cc[VSTOP] = 19;
    tty_term.c_cc[VSUSP] = 26;
    tty_term.c_cc[VREPRINT] = 18;
    tty_term.c_cc[VDISCARD] = 15;
    tty_term.c_cc[VWERASE] = 23;
    tty_term.c_cc[VLNEXT] = 22;

    edit_len = 0;
    edit_pos = 0;
    insert_mode = 1;
    literal_next = 0;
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
    raw_head = 0;
    raw_tail = 0;
    raw_count = 0;
    flow_stopped = 0;
    ixoff_stopped = 0;
    xcase_escape = 0;
    utf8_pending_len = 0;
    utf8_need = 0;

    console_prefix_len = 0;
    console_escape = 0;
    output_prev = 0;
    out_col = 0;
    out_has_col = 1;
    out_hold_head = 0;
    out_hold_tail = 0;
    out_hold_count = 0;
    output_stopped = 0;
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
    if ((tty_term.c_lflag & TOSTOP) == 0u)
        return 0;
    return tty_job_signal(p, FORTUNA_SIGTTOU);
}
