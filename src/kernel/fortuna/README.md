# Fortuna

Fortuna 是目标 RISC-V 32 位的新内核。当前是 P1：在 P0 的 S-mode 调度器上接通
Sv32 页表、第一个 U-mode 程序和 `ecall` 系统调用。

## P1 已接通

- OpenSBI 引导，内核在 S-mode、`0x80200000`。
- `trap.S` 保存 `x1..x31 / sepc / sstatus`；定时器、软件中断、PLIC 外部中断可用。
- `sched.c` 提供 32 级优先级、10 ms 定时抢占、定时阻塞和 idle。
- `vm.c` 建 Sv32 页表：内核 4 MiB 大页、PLIC/UART、用户代码页和用户栈页。
- `user/init.S` 链接在 `0x81000000`，在 U-mode 通过 `SYS_WRITE` 输出 `user hello`，
  再用 `SYS_EXIT` 退出。
- `syscall.c` 处理 `ecall from U-mode`，当前只有 write/exit。

## 构建

```bash
make          # RV32 S-mode + U-mode 内核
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
user hello
```

随后持续输出 `H`、`L`；输入字符回显成 `[x]`。

## 目录

```text
fortuna/
├─ main.c
├─ sched.c / sched.h
├─ trap.c / trap.h
├─ sbi.h
├─ vm.c / vm.h
├─ syscall.c / syscall.h
├─ process.c / process.h        # F001，仅 host 单测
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

汇编用 GNU as / clang 的 `.S`，不是 NASM；工具链是
`clang --target=riscv32-unknown-elf -march=rv32imac -mabi=ilp32`。

## 当前边界

- 只有一个固定地址的 U-mode 程序，没有 ELF 加载和 `fork/exec`。
- syscall 只有 `write/exit`，用户指针范围写死为 `0x81000000..0x81002000`。
- U-mode trap frame 目前落在用户栈上，靠 `sstatus.SUM` 让 S-mode 访问；
  还没有 `sscratch` 内核 trap 栈。
- 没有页错误处理、按进程页表、F001 进程合并、TTY、文件系统、shell。
- 没有优先级继承和硬实时最坏延迟统计。

## 下一步

F002 把内核线程和 F001 进程描述符合并，再做按进程页表和 ELF 加载；
之后接 TTY shell 和 VFS。
