# Fortuna

Fortuna 是 Aevum 的目标 RISC-V 内核，代码在 `src/kernel/fortuna/`。
它从零实现，不复用旧 x86 内核的代码；旧 x86 内核只作为行为对照。

当前是 P1：

- OpenSBI 以 M-mode 引导，内核在 S-mode、`0x80200000` 运行。
- S-mode trap frame、10 ms 定时器、固定优先级内核线程调度已接通。
- Sv32 页表启用，内核、PLIC、UART、用户代码页和用户栈页可访问。
- 第一个 U-mode 程序在 `0x81000000`，通过 `ecall` 调 `SYS_WRITE/SYS_EXIT`。
- UART0 通过 PLIC 中断接收，当前回显 `[字符]`。
- F001 进程描述符代码保留在树内，但只在 host 单测，不链接进内核。

F002 进程上下文、F003 家族树、按进程页表、ELF 加载、TTY shell、VFS 还没开始。

## 当前文件

```text
src/kernel/fortuna/
├─ main.c
├─ sched.c / sched.h
├─ trap.c / trap.h
├─ sbi.h
├─ vm.c / vm.h
├─ syscall.c / syscall.h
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
