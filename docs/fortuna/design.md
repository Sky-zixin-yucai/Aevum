# Fortuna 设计

Fortuna 的目标是一个能在 RISC-V 上从零启动、再演进到 U-mode 用户进程和文件系统的内核。
当前完成 P2.2.1：shell 从内核线程迁到 U-mode，补 `SYS_READ` 和只读 VFS syscall。

## P2.2.1 边界

P2.2.1 做四件事：

- `user/shell.c` 是 U-mode shell，链接在 `0x81000000`，不链接 libc。
- `SYS_READ` 阻塞读终端，返回一行；`SYS_WRITE` 输出；`SYS_EXIT` 退出。
- syscall 增加 VFS 枚举/读取、tick 和线程槽查询。
- `trap` 内的等待路径补 `sstatus.SIE`，让阻塞 syscall 能被定时器和 UART 唤醒。

P2.2.1 不做：

- `SYS_EXEC`、`fork`、ELF 加载、第二个用户程序。
- 用户库、文件描述符、重定向、管道、信号、作业控制。
- 独立内核 trap 栈；U-mode trap frame 仍在用户栈。
- virtio-blk 持久文件系统和可写 VFS。

## U-mode shell

- 编译 `user/shell.c`，用 `llvm-objcopy` 把 `.text/.rodata` 改名为
  `.user.text/.user.rodata`，链接到 `.user` 段 `0x81000000`。
- 用户栈 `0x81001000..0x81002000`，4 KiB。
- 没有 libc；`syscall3()` 用 `a0/a1/a2/a7` 和 `ecall`。
- shell 只使用栈上 `line[128]`、`name[24]`、`buf[128]`。
- 命令：`help/echo/uptime/ps/ls/cat/clear`。

## 阻塞 read

`SYS_READ` 调 `tty_read_line()`：

- 队列有行：复制到用户缓冲，返回长度。
- 队列空：当前线程 `BLOCKED`，`thread_sleep(1)`，每 10 ms 轮询。
- Ctrl-C：返回 `-1`，shell 重新打印提示符。

`thread_sleep()` 在 `wait_interrupt()` 中重新打开 `sstatus.SIE`。trap 入口默认
关闭 SIE，如果不打开，`wfi` 等不到定时器和 UART，shell 会永久卡住。
阻塞期间调度器可切到 idle；定时器或 UART 到达后，用户线程恢复并继续原 syscall。
这条路径仍把内核 C 栈放在用户栈上，是 P2.2.1 的临时边界，后续换独立内核 trap 栈。

## syscall ABI

| 号 | 名称 | 参数 | 返回 |
| --- | --- | --- | --- |
| 1 | `SYS_WRITE` | `a0=用户缓冲区`，`a1=长度` | 写入字节数 |
| 2 | `SYS_EXIT` | 无 | 不返回 |
| 3 | `SYS_READ` | `a0=用户缓冲区`，`a1=容量` | 行长度；Ctrl-C 返回 -1 |
| 4 | `SYS_VFS_COUNT` | 无 | 节点槽数 |
| 5 | `SYS_VFS_INFO` | `a0=槽`，`a1=名字缓冲`，`a2=容量` | 文件大小；失败 -1 |
| 6 | `SYS_VFS_OPEN` | `a0=路径` | 节点槽；失败 -1 |
| 7 | `SYS_VFS_READ` | `a0=槽`，`a1=缓冲`，`a2=容量` | 读取字节数 |
| 8 | `SYS_TICKS` | 无 | 10 ms tick |
| 9 | `SYS_THREAD_COUNT` | 无 | 线程槽数 |
| 10 | `SYS_THREAD_STAT` | `a0=槽` | `prio << 8 \| state`；未用 -1 |

所有用户指针限定在 `0x81000000..0x81002000`。

## trap 与调度

`trap.S` 在栈上保存 `x1..x31 / sepc / sstatus`，一帧 144 字节。
`trap_handler()` 处理定时器/软件中断/外部中断和 U-mode `ecall`。
软件中断用 `sip.SSIP` 触发主动 yield/sleep/exit；S-mode `ecall` 留给 SBI。

U-mode trap frame 落在用户栈上，靠 `sstatus.SUM` 让 S-mode 访问；内核线程
初始 frame 也带 SUM，避免切到 idle 后 SUM 丢失。后续换 `sscratch` 内核 trap 栈。

## 中断

- 定时器用 SBI `set_timer`，QEMU `virt` 时基 10 MHz，10 ms 一次。
- PLIC 用 S-mode context 1，UART0 IRQ 10。
- UART RX 只做输入，行编辑在 `tty.c`。

## 目录原则

`sched`、`trap`、`vm`、`syscall`、`tty`、`vfs`、`ramfs` 文件平铺；
`arch/riscv/`、`drivers/`、`user/` 承载明确边界，各带 README。
后续 VFS 目录文件超过三个再拆。

## 后续

F002 合并进程描述符与内核线程，补按进程页表；F003 家族树。
P2.2.2 补 `SYS_EXEC` 和第二个用户程序。
P4 virtio-blk 持久 FS；P5 重定向、管道、信号、作业控制。
