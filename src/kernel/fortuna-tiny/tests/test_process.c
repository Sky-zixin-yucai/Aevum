#include "error.h"
#include "process.h"
#include "task.h"

#include <stdio.h>
#include <string.h>

static unsigned char stacks[4][1024] __attribute__((aligned(16)));
static int failures;
static char last_output[64];
static size_t last_output_len;

void task_bootstrap(void)
{
}

void uart_putc(char c)
{
    if (last_output_len < sizeof(last_output) - 1u)
        last_output[last_output_len++] = c;
}

void uart_puts(const char *text)
{
    while (*text != '\0')
        uart_putc(*text++);
}

void uart_put_u32(unsigned int value)
{
    (void)value;
}

void uart_put_hex(unsigned int value)
{
    (void)value;
}

static void check_int(const char *what, int got, int want)
{
    if (got != want) {
        printf("FAIL %s: got %d want %d\n", what, got, want);
        failures++;
    }
}

static void noop_task(void *arg)
{
    (void)arg;
    for (;;)
        task_yield();
}

int main(void)
{
    struct tiny_process *proc;
    struct tiny_process *child;
    uint32_t pid1;
    uint32_t pid2;

    task_init();
    process_system_init();

    pid1 = (uint32_t)process_create("p1", noop_task, NULL, 1,
                                    stacks[0], sizeof(stacks[0]), 0u);
    check_int("first pid", (int)pid1, 1);
    proc = process_find(pid1);
    check_int("first found", proc != NULL, 1);
    check_int("first state", proc != NULL ? (int)proc->desc.state : -1,
              TINY_PROC_READY);
    check_int("first fd count", proc != NULL ? (int)proc->fd_count : -1, 3);
    check_int("first task bound", proc != NULL ? (int)proc->task_id : -1, 0);

    pid2 = (uint32_t)process_create("p2", noop_task, NULL, 1,
                                    stacks[1], sizeof(stacks[1]), pid1);
    check_int("second pid", (int)pid2, 2);
    child = process_find(pid2);
    check_int("second ppid", child != NULL ? (int)child->desc.ppid : -1, (int)pid1);
    check_int("second pgid inherits", (int)process_getpgid(pid2), (int)pid1);
    check_int("second sid inherits", (int)process_getsid(pid2), (int)pid1);
    check_int("setpgid", process_setpgid(pid2, 7u), ERR_OK);
    check_int("getpgid", (int)process_getpgid(pid2), 7);

    check_int("fd write", process_fd_write(pid2, 0, "hello", 5), 5);
    check_int("fd close", process_fd_close(pid2, 1), ERR_OK);
    check_int("fd close twice", process_fd_close(pid2, 1), ERR_INVAL);

    check_int("sigaction", process_sigaction(pid2, 10u, 0x1234u), ERR_OK);
    check_int("handler stored", child != NULL ?
              (int)child->sig.handler[10] : -1, 0x1234);
    check_int("sigkill handler rejected",
              process_sigaction(pid2, TINY_SIGKILL, 0x1234u), ERR_INVAL);
    check_int("sigmask", process_sigmask(pid2, 0xffffffffu), ERR_OK);
    check_int("mask low bits", child != NULL ? (int)child->sig.blocked : -1,
              0x7ffbfefeu);

    check_int("kill blocked term", process_kill(pid2, TINY_SIGTERM), ERR_OK);
    check_int("term deferred", child != NULL ? (int)child->desc.state : -1,
              TINY_PROC_READY);
    check_int("term pending", child != NULL ? (int)child->sig.pending : -1,
              (int)PROC_SIG_BIT(TINY_SIGTERM));

    check_int("kill term", process_kill(pid2, TINY_SIGKILL), ERR_OK);
    check_int("term state", child != NULL ? (int)child->desc.state : -1,
              TINY_PROC_ZOMBIE);
    check_int("term code", child != NULL ? (int)child->desc.exit_code : -1,
              (int)PROC_EXIT_STATUS(TINY_SIGKILL));

    check_int("release child", process_release(pid2), ERR_OK);
    check_int("child gone", process_find(pid2) == NULL, 1);

    check_int("release parent", process_release(pid1), ERR_OK);
    check_int("parent gone", process_find(pid1) == NULL, 1);

    if (last_output_len != 5u || memcmp(last_output, "hello", 5) != 0) {
        printf("FAIL console bytes\n");
        failures++;
    }

    if (failures != 0) {
        printf("fortuna-tiny process tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("fortuna-tiny process tests: OK\n");
    return 0;
}
