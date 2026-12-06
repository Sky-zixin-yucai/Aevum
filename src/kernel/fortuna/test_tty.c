#include <stdio.h>
#include <string.h>

#include "drivers/uart.h"
#include "process.h"
#include "sched.h"
#include "tty.h"

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
            failures++;                                                     \
        }                                                                   \
    } while (0)

static int failures;
static char output[8192];
static u32 output_len;
static u32 break_count;
static struct process current;

void uart_putc(char c)
{
    if (output_len < sizeof(output) - 1u)
        output[output_len++] = c;
    output[output_len] = '\0';
}

void uart_send_break(void)
{
    break_count++;
}

void uart_poll(void)
{
}

static u32 fake_ticks;

u32 sched_ticks(void)
{
    return fake_ticks;
}

struct process *process_current(void)
{
    return &current;
}

u32 process_signal_interrupt_pending(const struct process *p)
{
    (void)p;
    return 0;
}

u32 process_capacity(void)
{
    return 0;
}

struct process *process_at(u32 index)
{
    (void)index;
    return 0;
}

u32 process_getpgid(const struct process *p)
{
    (void)p;
    return 0;
}

int process_group_exists(u32 pgid)
{
    (void)pgid;
    return 0;
}

int process_group_in_session(u32 pgid, u32 sid)
{
    (void)pgid;
    (void)sid;
    return 0;
}

int process_signal_send(struct process *p, u32 sig)
{
    (void)p;
    (void)sig;
    return 0;
}

u32 process_signal_handler(const struct process *p, u32 sig)
{
    (void)p;
    (void)sig;
    return FORTUNA_SIG_DFL;
}

u32 process_signal_mask(const struct process *p)
{
    (void)p;
    return 0;
}

void thread_sleep(u32 ticks)
{
    fake_ticks += ticks;
}

/*
 * host 上没有调度器：拒绝挂起，让调用点退回一拍轮询，行为和接事件之前
 * 完全一致；唤醒也没什么可叫的。
 */
int sched_block_on(struct process *p, u32 kind, const void *obj, u32 max_ticks)
{
    (void)p;
    (void)kind;
    (void)obj;
    (void)max_ticks;
    return -1;
}

u32 sched_wake_waiters(u32 kind, const void *obj)
{
    (void)kind;
    (void)obj;
    return 0;
}

static void feed(const char *text)
{
    while (*text != '\0')
        tty_input(*text++);
}

static void clear_output(void)
{
    output_len = 0;
    output[0] = '\0';
}

static int read_line(char *buf, u32 cap)
{
    int n = tty_read_line(buf, cap);

    /* 大多数用例关心行内容；行终止符由 newline_preserved 单独验证。 */
    if (n > 0 && buf[n - 1] == '\n') {
        buf[n - 1] = '\0';
        n--;
    }
    return n;
}

static void start_prompt(void)
{
    tty_write("fortuna> ", 9);
}

static void test_insert_edit(void)
{
    char buf[32];

    tty_init();
    start_prompt();
    feed("abc");
    feed("\033[D\033[D");
    feed("X");
    feed("\r");
    CHECK(read_line(buf, sizeof(buf)) == 4);
    CHECK(strcmp(buf, "aXbc") == 0);

    feed("abcd");
    feed("\033[D\033[D");
    feed("\177");
    feed("\r");
    CHECK(read_line(buf, sizeof(buf)) == 3);
    CHECK(strcmp(buf, "acd") == 0);

    tty_init();
    start_prompt();
    feed("a\tb\r");
    CHECK(read_line(buf, sizeof(buf)) == 8);
    CHECK(strcmp(buf, "a      b") == 0);
}

static void test_history(void)
{
    char buf[32];

    tty_init();
    start_prompt();
    feed("first\r");
    CHECK(read_line(buf, sizeof(buf)) == 5);
    CHECK(strcmp(buf, "first") == 0);

    start_prompt();
    feed("second\r");
    CHECK(read_line(buf, sizeof(buf)) == 6);
    CHECK(strcmp(buf, "second") == 0);

    start_prompt();
    feed("\033[A");
    feed("\r");
    CHECK(read_line(buf, sizeof(buf)) == 6);
    CHECK(strcmp(buf, "second") == 0);

    start_prompt();
    feed("\033[A\033[A\033[B\r");
    CHECK(read_line(buf, sizeof(buf)) == 6);
    CHECK(strcmp(buf, "second") == 0);
}

static void test_kill_yank(void)
{
    char buf[32];

    tty_init();
    start_prompt();
    feed("one two");
    feed("\027"); /* Ctrl-W */
    feed("\r");
    CHECK(read_line(buf, sizeof(buf)) == 4);
    CHECK(strcmp(buf, "one ") == 0);

    tty_init();
    start_prompt();
    feed("abcdef");
    feed("\001\033[C\033[C\033[C\013\r"); /* Ctrl-A, right 3, Ctrl-K */
    CHECK(read_line(buf, sizeof(buf)) == 3);
    CHECK(strcmp(buf, "abc") == 0);

    tty_init();
    start_prompt();
    feed("abc");
    feed("\025\r"); /* Ctrl-U */
    CHECK(read_line(buf, sizeof(buf)) == 0);
    CHECK(strcmp(buf, "") == 0);
}

static void test_eof_and_interrupt(void)
{
    char buf[32];

    tty_init();
    start_prompt();
    tty_input(0x04);
    CHECK(read_line(buf, sizeof(buf)) == 0);

    tty_init();
    start_prompt();
    feed("partial");
    tty_input(0x04);
    CHECK(read_line(buf, sizeof(buf)) == 7);
    CHECK(memcmp(buf, "partial", 7) == 0);

    tty_init();
    start_prompt();
    feed("discard");
    tty_input(0x03);
    CHECK(read_line(buf, sizeof(buf)) == -1);
}

static void test_veof_partial(void)
{
    char buf[32];

    tty_init();
    start_prompt();
    feed("partial");
    tty_input(0x04);
    CHECK(tty_read_line(buf, sizeof(buf)) == 7);
    CHECK(memcmp(buf, "partial", 7) == 0);
}

static void test_canonical_newline(void)
{
    char buf[32];

    tty_init();
    start_prompt();
    feed("line\n");
    CHECK(tty_read_line(buf, sizeof(buf)) == 5);
    CHECK(memcmp(buf, "line\n", 5) == 0);
}

static void test_ansi_output(void)
{
    tty_init();
    start_prompt();
    feed("abc");
    feed("\033[D");
    feed("Z");
    CHECK(strstr(output, "\033[1D") != 0);
    CHECK(strstr(output, "Zc") != 0);
}

static void test_termios_ioctl(void)
{
    struct termios term;
    struct winsize win;
    char buf[32];

    tty_init();
    CHECK(tty_ioctl(&current, TCGETS, &term) == 0);
    CHECK((term.c_lflag & ICANON) != 0);
    CHECK((term.c_lflag & ECHO) != 0);
    CHECK((term.c_iflag & IUTF8) != 0);
    CHECK(term.c_cc[VINTR] == 3);
    CHECK(term.c_cc[VERASE] == 127);

    CHECK(tty_ioctl(&current, TIOCGWINSZ, &win) == 0);
    CHECK(win.ws_row == 24);
    CHECK(win.ws_col == 80);
    win.ws_row = 40;
    win.ws_col = 100;
    CHECK(tty_ioctl(&current, TIOCSWINSZ, &win) == 0);
    CHECK(tty_ioctl(&current, TIOCGWINSZ, &win) == 0);
    CHECK(win.ws_row == 40);
    CHECK(win.ws_col == 100);

    term.c_lflag &= ~(u32)(ICANON | ECHO);
    term.c_cc[VMIN] = 1;
    term.c_cc[VTIME] = 0;
    CHECK(tty_ioctl(&current, TCSETS, &term) == 0);
    feed("raw");
    CHECK(read_line(buf, sizeof(buf)) == 3);
    CHECK(strcmp(buf, "raw") == 0);
    CHECK(tty_ioctl(&current, TCFLSH, (void *)TCIFLUSH) == 0);
}

static void test_utf8_edit(void)
{
    char buf[32];

    tty_init();
    start_prompt();
    feed("\344\270\255a"); /* 中a */
    feed("\033[D");
    feed("b\r");
    CHECK(read_line(buf, sizeof(buf)) == 5);
    CHECK(strcmp(buf, "\344\270\255ba") == 0);

    tty_init();
    start_prompt();
    feed("\344\270\255");
    feed("\177\r");
    CHECK(read_line(buf, sizeof(buf)) == 0);
    CHECK(strcmp(buf, "") == 0);
}

static void test_escape_and_literal(void)
{
    char buf[32];

    tty_init();
    start_prompt();
    feed("one two");
    feed("\033b");
    feed("X\r");
    CHECK(read_line(buf, sizeof(buf)) == 8);
    CHECK(strcmp(buf, "one Xtwo") == 0);

    tty_init();
    start_prompt();
    feed("\026\003"); /* Ctrl-V Ctrl-C 应插入字面 ^C */
    feed("\r");
    CHECK(read_line(buf, sizeof(buf)) == 1);
    CHECK((unsigned char)buf[0] == 3);
}

static void test_horizontal_scroll(void)
{
    struct winsize win;
    char buf[512];
    u32 i;

    tty_init();
    win.ws_row = 24;
    win.ws_col = 12;
    win.ws_xpixel = 0;
    win.ws_ypixel = 0;
    CHECK(tty_ioctl(&current, TIOCSWINSZ, &win) == 0);
    start_prompt();
    for (i = 0; i < 30; i++)
        feed("abcdefghij");
    feed("\r");
    CHECK(read_line(buf, sizeof(buf)) == 300);
    CHECK(strstr(output, "<") != 0);
    CHECK(strstr(output, ">") != 0);
}

static void test_quit_signal(void)
{
    char buf[32];

    tty_init();
    start_prompt();
    feed("discard");
    tty_input(0x1C); /* Ctrl-\ */
    CHECK(read_line(buf, sizeof(buf)) == -1);
}

static void test_output_flags(void)
{
    struct termios term;

    tty_init();
    CHECK(tty_ioctl(&current, TCGETS, &term) == 0);
    term.c_oflag = OPOST | ONOCR;
    term.c_lflag &= ~(u32)ECHO;
    CHECK(tty_ioctl(&current, TCSETS, &term) == 0);

    clear_output();
    tty_write("\rA\rB", 4);
    CHECK(output[0] == 'A');
    CHECK(output[1] == '\r');
    CHECK(output[2] == 'B');

    term.c_oflag = OPOST | OLCUC;
    CHECK(tty_ioctl(&current, TCSETS, &term) == 0);
    clear_output();
    tty_write("ab", 2);
    CHECK(strcmp(output, "AB") == 0);

    term.c_oflag = OPOST;
    term.c_lflag |= XCASE;
    CHECK(tty_ioctl(&current, TCSETS, &term) == 0);
    clear_output();
    tty_write("ab", 2);
    CHECK(strcmp(output, "\\A\\B") == 0);
}

static void test_echo_flags(void)
{
    struct termios term;
    char buf[32];

    tty_init();
    CHECK(tty_ioctl(&current, TCGETS, &term) == 0);
    CHECK((term.c_lflag & ECHOE) != 0);
    start_prompt();
    clear_output();
    feed("ab\177\r");
    CHECK(read_line(buf, sizeof(buf)) == 1);
    CHECK(strcmp(buf, "a") == 0);
    CHECK(strstr(output, "\b \b") != 0);

    tty_init();
    CHECK(tty_ioctl(&current, TCGETS, &term) == 0);
    term.c_lflag |= ECHOPRT;
    CHECK(tty_ioctl(&current, TCSETS, &term) == 0);
    start_prompt();
    feed("ab\177\r");
    CHECK(read_line(buf, sizeof(buf)) == 1);
    CHECK(strcmp(buf, "a") == 0);
    CHECK(strstr(output, "\\b/") != 0);
}

static void test_pendin_and_break(void)
{
    struct termios term;
    char buf[32];
    char injected = 'x';

    tty_init();
    CHECK(tty_ioctl(&current, TCGETS, &term) == 0);
    start_prompt();
    CHECK(tty_ioctl(&current, TIOCSTI, &injected) == 0);
    CHECK(tty_ioctl(&current, TCGETS, &term) == 0);
    CHECK((term.c_lflag & PENDIN) != 0);
    feed("\r");
    CHECK(read_line(buf, sizeof(buf)) == 1);
    CHECK(strcmp(buf, "x") == 0);

    break_count = 0;
    CHECK(tty_ioctl(&current, TCSBRK, (void *)0) == 0);
    CHECK(break_count == 1);
    CHECK(tty_ioctl(&current, TCSBRK, (void *)1) == 0);
    CHECK(break_count == 1);
}

static void test_raw_vmin_vtime(void)
{
    struct termios term;
    char buf[16];
    u32 before;

    tty_init();
    CHECK(tty_ioctl(&current, TCGETS, &term) == 0);
    term.c_lflag &= ~(u32)(ICANON | ECHO);
    term.c_cc[VMIN] = 0;
    term.c_cc[VTIME] = 1;
    CHECK(tty_ioctl(&current, TCSETS, &term) == 0);
    before = sched_ticks();
    CHECK(read_line(buf, sizeof(buf)) == 0);
    CHECK(sched_ticks() >= before + 10u);

    tty_init();
    CHECK(tty_ioctl(&current, TCGETS, &term) == 0);
    term.c_lflag &= ~(u32)(ICANON | ECHO);
    term.c_cc[VMIN] = 5;
    term.c_cc[VTIME] = 0;
    CHECK(tty_ioctl(&current, TCSETS, &term) == 0);
    feed("abc");
    /* cap 小于 VMIN 时按 cap 返回，不能等 5 字节。 */
    CHECK(read_line(buf, 3) == 3);
    CHECK(strcmp(buf, "abc") == 0);
}

static void test_break(void)
{
    struct termios term;
    char buf[16];

    tty_init();
    start_prompt();
    tty_break();
    CHECK(read_line(buf, sizeof(buf)) == -1);

    tty_init();
    CHECK(tty_ioctl(&current, TCGETS, &term) == 0);
    term.c_iflag &= ~(u32)BRKINT;
    term.c_iflag |= PARMRK;
    CHECK(tty_ioctl(&current, TCSETS, &term) == 0);
    start_prompt();
    tty_break();
    tty_input('\r');
    CHECK(read_line(buf, sizeof(buf)) == 3);
    CHECK((unsigned char)buf[0] == 0xFF);
    CHECK(buf[1] == 0 && buf[2] == 0);
}

static void test_output_flow(void)
{
    tty_init();
    clear_output();
    CHECK(tty_ioctl(&current, TCXONC, (void *)TCOOFF) == 0);
    tty_write("held", 4);
    CHECK(output_len == 0);
    CHECK(tty_ioctl(&current, TCXONC, (void *)TCOON) == 0);
    CHECK(strcmp(output, "held") == 0);
    clear_output();
    CHECK(tty_ioctl(&current, TCXONC, (void *)TCOOFF) == 0);
    tty_write("drop", 4);
    {
        int queued = -1;
        CHECK(tty_ioctl(&current, TIOCOUTQ, &queued) == 0);
        CHECK(queued == 4);
    }
    CHECK(tty_ioctl(&current, TCFLSH, (void *)TCOFLUSH) == 0);
    CHECK(tty_ioctl(&current, TCXONC, (void *)TCOON) == 0);
    CHECK(output_len == 0);
    CHECK(tty_ioctl(&current, TCFLSH, (void *)9) == -1);
}

static void test_controlling_tty(void)
{
    tty_init();
    current.desc.pid = 1;
    current.desc.sid = 1;
    current.desc.pgid = 1;
    CHECK(tty_ioctl(&current, TIOCSCTTY, 0) == 0);
    CHECK(tty_foreground_pgrp(1) == 1);
    CHECK(tty_ioctl(&current, TIOCSCTTY, 0) == -1);

    current.desc.pid = 2;
    current.desc.sid = 1;
    CHECK(tty_ioctl(&current, TIOCSCTTY, 0) == -1);
    current.desc.pid = 0;
    current.desc.sid = 0;
    current.desc.pgid = 0;
}

int main(void)
{
    test_insert_edit();
    test_history();
    test_kill_yank();
    test_eof_and_interrupt();
    test_veof_partial();
    test_canonical_newline();
    test_ansi_output();
    test_termios_ioctl();
    test_utf8_edit();
    test_escape_and_literal();
    test_horizontal_scroll();
    test_quit_signal();
    test_output_flags();
    test_echo_flags();
    test_pendin_and_break();
    test_raw_vmin_vtime();
    test_break();
    test_output_flow();
    test_controlling_tty();

    if (failures != 0) {
        printf("tty tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("tty tests: OK\n");
    return 0;
}
