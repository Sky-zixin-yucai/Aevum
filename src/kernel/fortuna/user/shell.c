#include "types.h"

#define SYS_WRITE 1u
#define SYS_EXIT 2u
#define SYS_READ 3u
#define SYS_VFS_COUNT 4u
#define SYS_VFS_INFO 5u
#define SYS_VFS_OPEN 6u
#define SYS_VFS_READ 7u
#define SYS_TICKS 8u
#define SYS_THREAD_COUNT 9u
#define SYS_THREAD_STAT 10u

static long syscall3(long number, long a0, long a1, long a2)
{
    register long r_a0 __asm__("a0") = a0;
    register long r_a1 __asm__("a1") = a1;
    register long r_a2 __asm__("a2") = a2;
    register long r_a7 __asm__("a7") = number;

    __asm__ volatile("ecall"
                     : "+r"(r_a0)
                     : "r"(r_a1), "r"(r_a2), "r"(r_a7)
                     : "memory");
    return r_a0;
}

static void write_str(const char *s)
{
    u32 n = 0;

    while (s[n] != '\0')
        n++;
    syscall3(SYS_WRITE, (long)s, (long)n, 0);
}

static void write_char(char c)
{
    syscall3(SYS_WRITE, (long)&c, 1, 0);
}

static void write_u32(u32 value)
{
    char buf[10];
    u32 n = 0;

    if (value == 0) {
        write_char('0');
        return;
    }
    while (value != 0) {
        buf[n++] = (char)('0' + value % 10u);
        value /= 10u;
    }
    while (n != 0)
        write_char(buf[--n]);
}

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
    write_str("help    show this list\n");
    write_str("echo    print arguments\n");
    write_str("uptime  print scheduler ticks\n");
    write_str("ps      list scheduler slots\n");
    write_str("ls      list ramfs files\n");
    write_str("cat     print a ramfs file\n");
    write_str("clear   clear the terminal\n");
}

static void cmd_ls(void)
{
    long count = syscall3(SYS_VFS_COUNT, 0, 0, 0);
    long i;

    for (i = 0; i < count; i++) {
        char name[24];
        long size = syscall3(SYS_VFS_INFO, i, (long)name,
                             (long)sizeof(name));

        if (size < 0)
            continue;
        write_str("/");
        write_str(name);
        write_str("  ");
        write_u32((u32)size);
        write_str(" bytes\n");
    }
}

static void cmd_cat(const char *path)
{
    char buf[128];
    long index;
    long size;

    if (path == 0 || *path == '\0') {
        write_str("cat: missing path\n");
        return;
    }

    index = syscall3(SYS_VFS_OPEN, (long)path, 0, 0);
    if (index < 0) {
        write_str("cat: no such file: ");
        write_str(path);
        write_char('\n');
        return;
    }

    size = syscall3(SYS_VFS_READ, index, (long)buf, (long)sizeof(buf));
    if (size < 0) {
        write_str("cat: read failed\n");
        return;
    }
    for (long i = 0; i < size; i++)
        write_char(buf[i]);
    if (size == 0 || buf[size - 1] != '\n')
        write_char('\n');
}

static const char *state_name(long state)
{
    switch (state) {
    case 1:
        return "READY";
    case 2:
        return "RUNNING";
    case 3:
        return "BLOCKED";
    case 4:
        return "ZOMBIE";
    default:
        return "UNUSED";
    }
}

static void cmd_ps(void)
{
    long count = syscall3(SYS_THREAD_COUNT, 0, 0, 0);
    long i;

    write_str("ID PRI STATE\n");
    for (i = 0; i < count; i++) {
        long stat = syscall3(SYS_THREAD_STAT, i, 0, 0);

        if (stat < 0)
            continue;
        write_u32((u32)i);
        write_char(' ');
        write_u32((u32)(stat >> 8));
        write_char(' ');
        write_str(state_name(stat & 0xff));
        write_char('\n');
    }
}

static void cmd_uptime(void)
{
    long ticks = syscall3(SYS_TICKS, 0, 0, 0);

    write_str("ticks ");
    write_u32((u32)ticks);
    write_str(" (");
    write_u32((u32)(ticks / 100));
    write_str(" s)\n");
}

static void user_main(void)
{
    char line[128];

    write_str("Fortuna user shell (U-mode)\n");

    for (;;) {
        long len;
        char *cmd;
        char *arg = 0;
        char *p;

        write_str("fortuna> ");
        len = syscall3(SYS_READ, (long)line, (long)sizeof(line), 0);
        if (len < 0)
            continue;

        cmd = skip_spaces(line);
        trim_tail(cmd);
        if (*cmd == '\0')
            continue;

        for (p = cmd; *p != '\0'; p++) {
            if (*p == ' ' || *p == '\t') {
                *p = '\0';
                arg = skip_spaces(p + 1);
                trim_tail(arg);
                break;
            }
        }

        if (streq(cmd, "help")) {
            cmd_help();
        } else if (streq(cmd, "echo")) {
            write_str(arg != 0 ? arg : "");
            write_char('\n');
        } else if (streq(cmd, "uptime")) {
            cmd_uptime();
        } else if (streq(cmd, "ps")) {
            cmd_ps();
        } else if (streq(cmd, "ls")) {
            cmd_ls();
        } else if (streq(cmd, "cat")) {
            cmd_cat(arg);
        } else if (streq(cmd, "clear")) {
            write_str("\033[2J\033[H");
        } else {
            write_str("sh: ");
            write_str(cmd);
            write_str(": not found\n");
        }
    }
}

void user_entry(void) __attribute__((noreturn));

void user_entry(void)
{
    user_main();
    syscall3(SYS_EXIT, 0, 0, 0);
    for (;;)
        ;
}
