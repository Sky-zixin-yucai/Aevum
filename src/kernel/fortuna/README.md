# Fortuna

Fortuna 是目标 RISC-V 32 位的新内核。当前处于 P0：OpenSBI + S-mode、定时器抢占、
固定优先级内核线程调度、UART 中断接收。

## P0 已接通

- `arch/riscv/start.S`：设置启动栈、清 BSS、跳 `main`。
- `arch/riscv/trap.S`：S-mode trap frame，保存 `x1..x31 / sepc / sstatus`。
- `arch/riscv/linker.ld`：内核链接在 `0x80200000`，由 OpenSBI 以 S-mode 跳入。
- `trap.c`：定时器、软件中断、PLIC 外部中断入口。
- `sched.c`：4 个静态内核线程、32 级优先级、抢占、定时阻塞和 idle。
- `drivers/uart.c`：16550 输出与 RX 中断；当前 IRQ 里回显 `[字符]`。
- `drivers/plic.c`：QEMU `virt` PLIC，UART0 IRQ 10。

`main` 建立 idle、低优先级 `L` 和高优先级 `H` 两个测试线程。定时器 10 ms 一次，
`H` 睡 10 tick，`L` 睡 5 tick，串口能看到 `H/L` 交替。

## 构建

```bash
make          # RV32 S-mode 内核
make test     # F001 host 单测
make run      # OpenSBI + QEMU virt
```

`make run` 等价于：

```bash
qemu-system-riscv32 -machine virt -m 128M -nographic -bios default \
  -kernel build/rv32/kernel.elf
```

预期输出开头：

```text
Fortuna S-mode boot
threads ready
```

随后持续输出 `H`、`L`；从终端输入字符会回显成 `[x]`。

## 目录

```text
fortuna/
├─ main.c
├─ sched.c / sched.h
├─ trap.c / trap.h
├─ sbi.h
├─ process.c / process.h        # F001，仅 host 单测
├─ test_process.c
├─ Makefile
├─ arch/riscv/
│  ├─ start.S
│  ├─ trap.S
│  ├─ linker.ld
│  └─ README.md
└─ drivers/
   ├─ uart.c / uart.h
   ├─ plic.c / plic.h
   └─ README.md
```

汇编用 GNU as / clang 的 `.S`，不是 NASM；工具链是
`clang --target=riscv32-unknown-elf -march=rv32imac -mabi=ilp32`。

## 当前边界

- 内核是 S-mode，但还没有 U-mode、Sv32 和 syscall。
- `sched.c` 用的是内核线程描述符；F001 `process.c` 仍只在 host 单测里，不链接进内核。
- 没有文件系统、TTY、shell、管道、信号和作业控制。
- 没有优先级继承，也没有硬实时延迟统计。

## 下一步

F002 把内核线程和 F001 进程描述符合并，补上下文切换入口和 U-mode/syscall 基础；
之后再接 TTY shell 和 VFS。
