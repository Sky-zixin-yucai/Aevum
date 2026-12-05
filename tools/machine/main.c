/*
 * 机器入口。
 *
 *   machine <kernel.elf>            交互：UART 接键盘，窗口是下一步的事
 *   machine <kernel.elf> <steps>    批处理：跑完步数就停，测点用
 *
 * 交互这一层只做三件事：把键盘字节按进 UART 收件箱、把 UART 打出来的
 * 字节交给 stdout、Ctrl-] 退出。vma 那种"先跑够再交给人"的批处理也保留，
 * 因为验收脚本要靠它复现。
 */
#include "rv32.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>

static struct termios tty_saved;
static int tty_saved_ok;

static void tty_raw(void)
{
    struct termios t;

    if (!isatty(0))
        return;
    if (tcgetattr(0, &tty_saved) != 0)
        return;
    tty_saved_ok = 1;
    t = tty_saved;
    t.c_lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
    t.c_iflag &= ~(IXON | ICRNL | INLCR | BRKINT);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSANOW, &t);
}

static void tty_restore(void)
{
    if (tty_saved_ok)
        tcsetattr(0, TCSANOW, &tty_saved);
}

/* 读键盘，最多把 64 个字节按进去。返回按进去的个数，-1 表示要退出。 */
static int feed_keyboard(struct machine *m)
{
    unsigned char buf[64];
    ssize_t n;
    int fed = 0;

    for (;;) {
        n = read(0, buf, sizeof(buf));
        if (n <= 0)
            break;
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] == 0x1d) /* Ctrl-] 退出 */
                return -1;
            if (buf[i] == '\n')
                machine_push_rx(m, '\r');
            else if (buf[i] == 0x7f)
                machine_push_rx(m, 0x08);
            else
                machine_push_rx(m, buf[i]);
            fed++;
        }
        if ((size_t)n < sizeof(buf))
            break;
    }
    return fed;
}

extern unsigned long long g_traps;

int main(int argc, char **argv)
{
    struct machine m;
    int batch = 0;
    unsigned long long steps = 0;

    if (argc < 2) {
        fprintf(stderr, "usage: %s <kernel.elf> [steps]\n", argv[0]);
        return 2;
    }
    if (argc > 2) {
        char *end = 0;
        steps = strtoull(argv[2], &end, 0);
        if (end && *end == 0) {
            batch = 1;
        } else {
            fprintf(stderr, "machine: bad step count '%s'\n", argv[2]);
            return 2;
        }
    }

    machine_init(&m);
    if (machine_load_elf(&m, argv[1]) != 0)
        return 1;

    if (getenv("MDUMP")) {
        unsigned long a = strtoul(getenv("MDUMP"), 0, 0);
        int n = getenv("MDUMPN") ? atoi(getenv("MDUMPN")) : 128;
        if (a >= MACHINE_RAM_BASE && a - MACHINE_RAM_BASE < MACHINE_RAM_SIZE) {
            const unsigned char *p = m.ram + (a - MACHINE_RAM_BASE);
            for (int i = 0; i < n; i += 16) {
                fprintf(stderr, "%08lx ", a + (unsigned long)i);
                for (int j = 0; j < 16 && i + j < n; j++)
                    fprintf(stderr, "%02x ", p[i + j]);
                fprintf(stderr, " |");
                for (int j = 0; j < 16 && i + j < n; j++) {
                    unsigned char c = p[i + j];
                    fputc(c >= 32 && c < 127 ? c : '.', stderr);
                }
                fprintf(stderr, "|\n");
            }
        }
    }

    if (batch) {
        machine_run(&m, steps);
        fflush(stdout);
        fprintf(stderr, "\n[machine] pc=0x%08x priv=%u halt=%d uart_bytes=%u traps=%llu\n",
                m.pc, m.priv, m.halt, m.uart_writes, g_traps);
        free(m.ram);
        return 0;
    }

    tty_raw();
    atexit(tty_restore);

    for (;;) {
        int fed;
        fd_set rfds;
        struct timeval tv;

        machine_run(&m, 200000);
        fflush(stdout);
        if (m.halt)
            break;

        FD_ZERO(&rfds);
        FD_SET(0, &rfds);
        tv.tv_sec = 0;
        tv.tv_usec = 1000;
        if (select(1, &rfds, 0, 0, &tv) > 0) {
            fed = feed_keyboard(&m);
            if (fed < 0)
                break;
        }
    }

    tty_restore();
    fflush(stdout);
    fprintf(stderr, "\n[machine] pc=0x%08x priv=%u halt=%d uart_bytes=%u traps=%llu\n",
            m.pc, m.priv, m.halt, m.uart_writes, g_traps);
    free(m.ram);
    return 0;
}
