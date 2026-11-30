# Fortuna

Fortuna 是目标 RISC-V 32 位的新内核。当前是 P2.2.1：shell 已经迁到 U-mode，
通过 `SYS_READ` 阻塞读终端，并用 syscall 访问调度器和只读 ramfs。

## 已接通

- OpenSBI 引导，内核在 S-mode、`0x80200000`；Sv32 + U-mode + 系统调用。
- `trap.S` 保存 `x1..x31 / sepc / sstatus`；定时器、软件中断、PLIC 外部中断可用。
- `sched.c` 提供 32 级优先级、10 ms 定时抢占、定时阻塞和 idle。
- `user/shell.c` 链接在 `0x81000000`，运行 U-mode shell；提示符 `fortuna> `。
- `SYS_READ` 阻塞等待终端行；`SYS_WRITE` 输出；`SYS_EXIT` 退出线程。
- syscall 还提供 VFS 枚举/读取、tick 和线程槽查询。
- `tty.c` 维护编辑行、4 行输入队列、回显、退格和 Ctrl-C。
- `vfs.c` + `ramfs.c`：三个只读 `.rodata` 文件，没有块设备。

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
Fortuna user shell (U-mode)
fortuna>
```

shell 内建命令：

```text
help    show this list
echo    print arguments
uptime  print scheduler ticks
ps      list scheduler slots
ls      list ramfs files
cat     print a ramfs file
clear   clear the terminal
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
   ├─ shell.c                  # U-mode shell
   └─ README.md
```

汇编用 GNU as / clang 的 `.S`，不是 NASM；工具链是
`clang --target=riscv32-unknown-elf -march=rv32imac -mabi=ilp32`。
用户 shell 先编译成对象，再由 `llvm-objcopy` 把 `.text/.rodata` 改名为
`.user.text/.user.rodata`，链接进内核的 `.user` 段。

## 当前边界

- U-mode shell 没有 `exec`、`fork` 和 ELF 加载；没有第二用户程序。
- 没有重定向、管道、作业控制、信号和前后台。
- `SYS_READ` 通过 TTY 每 10 ms 轮询实现阻塞，不是真正的等待队列。
- `cat` 单次最多读 128 字节；当前 ramfs 文件都小于这个上限。
- VFS 是平铺只读节点，没有目录、inode、fd、写和权限。
- 文件内容在 `.rodata`，不是磁盘；没有 virtio-blk 持久文件系统。
- U-mode trap frame 仍在用户栈上，靠 `sstatus.SUM`；没有独立内核 trap 栈。
- 没有页错误处理、按进程页表、优先级继承和硬实时最坏延迟统计。

## 下一步

补 `SYS_EXEC` 和第二用户程序，把 shell 的命令执行从内建函数推进到加载；
再接 virtio-blk 持久 FS，最后做重定向、管道和作业控制。
