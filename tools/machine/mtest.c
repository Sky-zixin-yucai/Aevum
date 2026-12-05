/* 控制台批处理：验证同一份 rv32.c 在 Windows 上跑出的 UART 输出。 */
#include <stdio.h>
#include <stdlib.h>
#include "rv32.h"

int main(int argc, char **argv)
{
    struct machine m;
    unsigned long long steps = 15000000ull;

    if (argc < 2) {
        fprintf(stderr, "usage: mtest <elf> [steps]\n");
        return 2;
    }
    if (argc > 2)
        steps = _strtoui64(argv[2], NULL, 10);

    machine_init(&m);
    if (!m.ram) {
        fprintf(stderr, "out of memory\n");
        return 1;
    }
    if (machine_load_elf(&m, argv[1]) != 0)
        return 1;
    machine_run(&m, steps);
    fprintf(stderr, "\n[mtest] pc=0x%08x halted=%d uart=%u\n", m.pc, m.halt,
            m.uart_writes);
    free(m.ram);
    return 0;
}
