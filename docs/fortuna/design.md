# Fortuna 设计

Fortuna 的目标是一个能在 RISC-V 上从零启动、再演进到 U-mode 用户进程和文件系统的内核。
当前完成 P2.1：P1 的 Sv32 + U-mode 之上，加 UART 行规程和最小内核 shell。

## P2.1 边界

P2.1 做四件事：

- UART RX 中断把字符交给 `tty_input()`，不再直接回显。
- TTY 维护编辑行、回显、退格、Ctrl-C 和 4 行输入队列。
- 内核 shell 线程读行，支持 `help / echo / uptime / ps / clear`。
- shell 线程优先级 4；idle 仍是 0，用户测试线程仍是 7。

P2.1 不做：

- 把 shell 放到 U-mode；没有 `SYS_READ`、`exec` 和用户库。
- 重定向、管道、作业控制、前后台和信号。
- 文件系统、页错误处理、按进程页表。
- 阻塞等待队列；`tty_read_line` 每 10 ms 轮询。

## 终端语义

- 只处理可打印 ASCII（`0x20..0x7e`）；控制字符忽略。
- `\r`/`\n` 结束一行，回显 `\r\n`。
- 退格 `0x7f`/`0x08` 删除一个字符，向终端发 `\b \b`。
- Ctrl-C `0x03` 丢弃当前编辑行，置中断标志，回显 `^C`。
- 4 行环形队列；队列满时响铃，丢弃新行。
- shell 取一行后复制到调用者缓冲，队列头前进。

这里没有 POSIX 行规程的 canonical/raw 模式、信号生成和终端属性；
它只是把串口输入整理成可读的行。

## shell

shell 是内核线程，不是用户进程：

- 提示符 `fortuna> `。
- `help`、`echo`、`uptime`、`ps`、`clear` 五个内建命令。
- `ps` 读调度器槽，显示 ID、优先级、状态；不读取 F001 进程表。
- 未知命令输出 `sh: <cmd>: not found`。

这么做的原因是 P1 只有固定地址的 U-mode 程序和 `write/exit`；在 `SYS_READ`
和 `exec` 之前，先把 TTY 与命令解析跑通，避免把 shell 和地址空间问题混在一起。

## trap 与调度

`trap.S` 在栈上保存 `x1..x31 / sepc / sstatus`，一帧 144 字节。
`trap_handler()` 处理定时器/软件中断/外部中断和 U-mode `ecall`。
需要切换时，当前线程保存 frame 指针，`sret` 恢复目标线程的 frame 和栈。

软件中断用 `sip.SSIP` 触发主动 yield/sleep/exit；S-mode `ecall` 留给 SBI。
U-mode trap frame 落在用户栈上，靠 `sstatus.SUM` 让 S-mode 访问；后续换
`sscratch` 内核 trap 栈。

## 中断

- 定时器用 SBI `set_timer`，QEMU `virt` 时基 10 MHz，10 ms 一次。
- PLIC 用 S-mode context 1，UART0 IRQ 10。
- UART RX 只做输入，行编辑在 `tty.c`。

## 目录原则

`sched`、`trap`、`vm`、`syscall`、`tty`、`shell` 文件平铺；`arch/riscv/`、
`drivers/`、`user/` 承载明确边界，各带 README。后续 VFS 模块文件超过三个再拆。

## 后续

F002 合并进程描述符与内核线程，补按进程页表；F003 家族树。
P2.2 把 shell 迁到 U-mode，补 `SYS_READ`/`exec`。
P3/P4 VFS + ramfs + virtio 持久文件系统；P5 重定向、管道、信号、作业控制。
