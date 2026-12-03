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
static struct process current;

void uart_putc(char c)
{
    if (output_len < sizeof(output) - 1u)
        output[output_len++] = c;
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

void thread_sleep(u32 ticks)
{
    (void)ticks;
}

static void feed(const char *text)
{
    while (*text != '\0')
        tty_input(*text++);
}

static int read_line(char *buf, u32 cap)
{
    int n = tty_read_line(buf, cap);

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
    CHECK(read_line(buf, sizeof(buf)) == 2);
    CHECK(strcmp(buf, "ab") == 0);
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
    feed("discard");
    tty_input(0x03);
    CHECK(read_line(buf, sizeof(buf)) == -1);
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

int main(void)
{
    test_insert_edit();
    test_history();
    test_kill_yank();
    test_eof_and_interrupt();
    test_ansi_output();

    if (failures != 0) {
        printf("tty tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("tty tests: OK\n");
    return 0;
}
