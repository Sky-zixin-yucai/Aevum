# Fortuna

Fortuna 是 Aevum 的目标 RISC-V 内核，代码在 `src/kernel/fortuna/`。
它从零实现，不复用旧 x86 内核的代码；旧 x86 内核只作为行为对照。

当前是 P2.1：

- OpenSBI 以 M-mode 引导，内核在 S-mode、`0x80200000` 运行。
- S-mode trap frame、10 ms 定时器、固定优先级内核线程调度已接通。
- Sv32 页表启用；启动时跑一个 U-mode 程序，通过 `SYS_WRITE` 输出 `user hello`。
- UART RX 接 TTY 行规程；串口 shell 提供 `help / echo / uptime / ps / clear`。
- F001 进程描述符代码保留在树内，但只在 host 单测，不链接进内核。

F002 进程上下文、F003 家族树、U-mode shell、按进程页表、VFS 还没开始。

## 当前文件

```text
src/kernel/fortuna/
├─ main.c
├─ sched.c / sched.h
├─ trap.c / trap.h
├─ sbi.h
├─ vm.c / vm.h
├─ syscall.c / syscall.h
├─ tty.c / tty.h
├─ shell.c / shell.h
├─ process.c / process.h
├─ test_process.c
├─ Makefile
├─ arch/riscv/
│  ├─ start.S
│  ├─ trap.S
│  ├─ linker.ld
│  └─ README.md
├─ drivers/
│  ├─ uart.c / uart.h
│  ├─ plic.c / plic.h
│  └─ README.md
└─ user/
   ├─ init.S
   └─ README.md
```

阅读顺序：本页 → [design.md](design.md) → [usage.md](usage.md) → [任务记录](../kernel/fortuna-tasks.md)。
