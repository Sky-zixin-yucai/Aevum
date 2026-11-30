# Fortuna

Fortuna 是目标 RISC-V 32 位的新内核。当前是 P2.1：在 P1 的 Sv32 + U-mode 基础上，
接上 UART 行规程和最小内核 shell。

## 已接通

- OpenSBI 引导，内核在 S-mode、`0x80200000`；Sv32 + 一个 U-mode 程序可用。
- `trap.S` 保存 `x1..x31 / sepc / sstatus`；定时器、软件中断、PLIC 外部中断可用。
- `sched.c` 提供 32 级优先级、10 ms 定时抢占、定时阻塞和 idle。
- `user/init.S` 启动时通过 `SYS_WRITE` 输出 `user hello`，再用 `SYS_EXIT` 退出。
- `tty.c` 维护编辑行、4 行输入队列、回显、退格和 Ctrl-C。
- `shell.c` 是内核线程，提供 `help / echo / uptime / ps / clear` 五个命令。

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
shell ready
user hello
Fortuna shell
fortuna>
```

随后可以在 `fortuna>` 后输入命令。`echo hi` 输出 `hi`，`ps` 列出调度器槽，
`uptime` 打印 10 ms tick，`clear` 发送 ANSI 清屏，`help` 列出命令。

## 目录

```text
fortuna/
├─ main.c
├─ sched.c / sched.h
├─ trap.c / trap.h
├─ sbi.h
├─ vm.c / vm.h
├─ syscall.c / syscall.h
├─ tty.c / tty.h
├─ shell.c / shell.h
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

- shell 是内核线程，不是 U-mode 用户进程；还没有 `SYS_READ` 和 `exec`。
- 没有重定向、管道、作业控制、信号和前后台；Ctrl-C 只丢弃当前编辑行。
- `tty_read_line` 每 10 ms 轮询，不是阻塞等待队列。
- 只有一个固定地址的 U-mode 程序；syscall 只有 `write/exit`。
- U-mode trap frame 仍在用户栈上，靠 `sstatus.SUM` 访问。
- 没有文件系统、页错误处理、按进程页表、ELF 加载。
- 没有优先级继承和硬实时最坏延迟统计。

## 下一步

把 shell 迁到 U-mode：补 `SYS_READ`、最小用户库和 `SYS_EXEC`；
再接 VFS/ramfs，最后做重定向、管道和作业控制。
