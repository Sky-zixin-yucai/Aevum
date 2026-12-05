/*
 * 一台 RV32 机器的状态。
 *
 * 这里不写"模拟器框架"，只有机器该有的东西：内存、寄存器、CSR、
 * 三个设备（UART、CLINT、PLIC）和一个取指执行循环。
 *
 * 特权级按 S-mode 起步：fortuna 的 _start 就是在 S 模式被 OpenSBI
 * 交过来的，链接在 0x80200000。自己当固件，就不需要 medeleg、PMP
 * 那一套搬运，SBI 只留 set_timer 一条，直接改 mtimecmp 就返回。
 */
#ifndef MACHINE_RV32_H
#define MACHINE_RV32_H

#include <stdint.h>

#define MACHINE_RAM_BASE 0x80000000u
#define MACHINE_RAM_SIZE (128u << 20)

/* 设备窗，与 qemu virt 对齐，内核的驱动就按这些地址编的。 */
#define MACHINE_UART_BASE 0x10000000u
#define MACHINE_CLINT_BASE 0x02000000u
#define MACHINE_PLIC_BASE 0x0c000000u
#define MACHINE_VIRTIO_BASE 0x10001000u

/* 特权级。 */
#define PRIV_U 0u
#define PRIV_S 1u
#define PRIV_M 3u

/* UART 收件箱：宿主把键盘字节按进来，机器从 RHR 取走。 */
#define MACHINE_RX_MAX 512u

struct machine {
    uint8_t *ram;
    uint32_t x[32];
    uint32_t pc;

    /* M 模式 CSR，只留真正用到的。 */
    uint32_t mstatus;
    uint32_t mtvec;
    uint32_t mepc;
    uint32_t mcause;
    uint32_t mtval;
    uint32_t mscratch;
    uint32_t medeleg;
    uint32_t mideleg;
    uint32_t mie;
    uint32_t mip;
    uint32_t mcounteren;

    /* S 模式 CSR。sstatus/sie/sip 与 mstatus/mie/mip 共用位域，直接映射。 */
    uint32_t stvec;
    uint32_t sepc;
    uint32_t scause;
    uint32_t stval;
    uint32_t sscratch;
    uint32_t satp;

    uint64_t mtime;
    uint64_t mtimecmp;

    uint32_t priv;

    /* 上一条 UART 写出去的字，测试用来判断跑到哪一步。 */
    uint32_t uart_writes;
    int halt;
    int exit_code;

    /* UART 收件箱。 */
    uint8_t rx[MACHINE_RX_MAX];
    uint32_t rx_head;
    uint32_t rx_tail;
};

void machine_init(struct machine *m);
int machine_load_elf(struct machine *m, const char *path);
int machine_run(struct machine *m, uint64_t max_steps);

/* 宿主按键进队，满了丢新的。 */
void machine_push_rx(struct machine *m, uint8_t c);
int machine_rx_empty(const struct machine *m);

/*
 * UART 字节出口。默认写 stdout（控制台版）；窗口版把它换成自己的
 * 终端网格，机器本体不用知道有没有窗口。
 */
extern void (*machine_uart_hook)(uint8_t ch);

/* 设备访问，给解释器用。 */
uint8_t machine_load8(struct machine *m, uint32_t addr, int *fault);
uint16_t machine_load16(struct machine *m, uint32_t addr, int *fault);
uint32_t machine_load32(struct machine *m, uint32_t addr, int *fault);
void machine_store8(struct machine *m, uint32_t addr, uint8_t v, int *fault);
void machine_store16(struct machine *m, uint32_t addr, uint16_t v, int *fault);
void machine_store32(struct machine *m, uint32_t addr, uint32_t v, int *fault);

#endif
