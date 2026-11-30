# Fortuna

Fortuna 是目标 RISC-V 32 位的新内核。当前是 P3.1：在 P2.1 的串口 shell 上，
接第一层只读 VFS/ramfs；块设备持久化还没开始。

## 已接通

- OpenSBI 引导，内核在 S-mode、`0x80200000`；Sv32 + 一个 U-mode 程序可用。
- `trap.S` 保存 `x1..x31 / sepc / sstatus`；定时器、软件中断、PLIC 外部中断可用。
- `sched.c` 提供 32 级优先级、10 ms 定时抢占、定时阻塞和 idle。
- `user/init.S` 启动时通过 `SYS_WRITE` 输出 `user hello`，再用 `SYS_EXIT` 退出。
- `tty.c` 维护编辑行、4 行输入队列、回显、退格和 Ctrl-C。
- `shell.c` 是内核线程，提供 `help / echo / uptime / ps / ls / cat / clear`。
- `vfs.c` + `ramfs.c`：三个只读文件，内容在 `.rodata`，没有块设备。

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

`ls` 列出 `/motd`、`/README`、`/hello.txt`；`cat /motd` 打印文件内容；
`ps` 列出调度器槽；`uptime` 打印 10 ms tick。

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
├─ vfs.c / vfs.h
├─ ramfs.c / ramfs.h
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

- VFS 是平铺的 8 个静态节点，没有目录、inode、fd、写和权限。
- 文件内容来自 `.rodata`，不是磁盘；没有 virtio-blk 持久文件系统。
- shell 是内核线程，不是 U-mode 用户进程；没有 `SYS_READ` 和 `exec`。
- 没有重定向、管道、作业控制、信号和前后台。
- `tty_read_line` 每 10 ms 轮询，不是阻塞等待队列。
- 只有一个固定地址的 U-mode 程序；syscall 只有 `write/exit`。
- U-mode trap frame 仍在用户栈上，靠 `sstatus.SUM` 访问。
- 没有页错误处理、按进程页表、ELF 加载、优先级继承和硬实时最坏延迟统计。

## 下一步

把 shell 迁到 U-mode，补 `SYS_READ`、最小用户库和 `SYS_EXEC`；
再接 virtio-blk 持久 FS，最后做重定向、管道和作业控制。
