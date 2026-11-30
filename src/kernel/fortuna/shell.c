#include "shell.h"

#include "drivers/uart.h"
#include "ramfs.h"
#include "sched.h"
#include "tty.h"
#include "types.h"
#include "vfs.h"

static int streq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static char *skip_spaces(char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    return s;
}

static void trim_tail(char *s)
{
    u32 n = 0;

    while (s[n] != '\0')
        n++;
    while (n != 0 && (s[n - 1u] == ' ' || s[n - 1u] == '\t'))
        n--;
    s[n] = '\0';
}

static void cmd_help(void)
{
    uart_puts("help    show this list\n");
    uart_puts("echo    print arguments\n");
    uart_puts("uptime  print scheduler ticks\n");
    uart_puts("ps      list scheduler slots\n");
    uart_puts("ls      list ramfs files\n");
    uart_puts("cat     print a ramfs file\n");
    uart_puts("clear   clear the terminal\n");
}

static void cmd_ps(void)
{
    u32 i;

    uart_puts("ID PRI STATE\n");
    for (i = 0; i < sched_thread_capacity(); i++) {
        u8 prio;
        u8 state;

        if (!sched_thread_info(i, &prio, &state))
            continue;
        uart_put_u32(i);
        uart_putc(' ');
        uart_put_u32(prio);
        uart_putc(' ');
        uart_puts(sched_state_name(state));
        uart_putc('\n');
    }
}

static void cmd_ls(void)
{
    u32 i;

    for (i = 0; i < vfs_capacity(); i++) {
        const struct vfs_node *node = vfs_at(i);

        if (node == 0)
            continue;
        uart_putc('/');
        uart_puts(node->name);
        uart_puts("  ");
        uart_put_u32(node->size);
        uart_puts(" bytes\n");
    }
}

static void cmd_cat(const char *path)
{
    const struct vfs_node *node;
    u32 i;

    if (path == 0 || *path == '\0') {
        uart_puts("cat: missing path\n");
        return;
    }

    node = vfs_lookup(path);
    if (node == 0) {
        uart_puts("cat: no such file: ");
        uart_puts(path);
        uart_putc('\n');
        return;
    }

    for (i = 0; i < node->size; i++)
        uart_putc(node->data[i]);
    if (node->size == 0 || node->data[node->size - 1u] != '\n')
        uart_putc('\n');
}

void shell_main(void *arg)
{
    char line[128];
    (void)arg;

    uart_puts("Fortuna shell\n");

    for (;;) {
        int len;
        char *cmd;
        char *cmd_arg = 0;
        char *p;

        uart_puts("fortuna> ");
        len = tty_read_line(line, sizeof(line));
        if (len < 0)
            continue;

        cmd = skip_spaces(line);
        trim_tail(cmd);
        if (*cmd == '\0')
            continue;

        for (p = cmd; *p != '\0'; p++) {
            if (*p == ' ' || *p == '\t') {
                *p = '\0';
                cmd_arg = skip_spaces(p + 1);
                trim_tail(cmd_arg);
                break;
            }
        }

        if (streq(cmd, "help")) {
            cmd_help();
        } else if (streq(cmd, "echo")) {
            uart_puts(cmd_arg != 0 ? cmd_arg : "");
            uart_putc('\n');
        } else if (streq(cmd, "uptime")) {
            uart_puts("ticks ");
            uart_put_u32(sched_ticks());
            uart_puts(" (");
            uart_put_u32(sched_ticks() / 100u);
            uart_puts(" s)\n");
        } else if (streq(cmd, "ps")) {
            cmd_ps();
        } else if (streq(cmd, "ls")) {
            cmd_ls();
        } else if (streq(cmd, "cat")) {
            cmd_cat(cmd_arg);
        } else if (streq(cmd, "clear")) {
            uart_puts("\033[2J\033[H");
        } else {
            uart_puts("sh: ");
            uart_puts(cmd);
            uart_puts(": not found\n");
        }
    }
}
