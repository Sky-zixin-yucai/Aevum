# Fortuna 设计

Fortuna 的目标是一个能在 RISC-V 上从零启动、再演进到 U-mode 用户进程和文件系统的内核。
当前完成 P1：在 P0 的 S-mode 抢占调度器上接通 Sv32、第一个 U-mode 程序和 syscall。

## P1 边界

P1 做四件事：

- Sv32 根页表，映射内核、PLIC、UART、用户代码页和用户栈页。
- 第一个 U-mode 程序固定在 `0x81000000`，栈在 `0x81001000..0x81002000`。
- `ecall from U-mode` 分派到 `syscall_dispatch()`。
- `SYS_WRITE` 输出用户字符串，`SYS_EXIT` 结束用户线程。

P1 不做：

- 页错误处理、按进程页表、ELF 加载、`fork/exec`。
- F001 进程描述符和内核线程的合并。
- TTY、shell、文件系统、管道、信号、作业控制。
- 优先级继承、硬实时最坏延迟统计。

## 页表

只建一张全局页表，不做每进程地址空间：

- 内核 `0x80000000` 4 MiB 大页，S-mode RWX。
- PLIC `0x0c000000`、UART `0x10000000` 4 MiB 大页，S-mode RW。
- 用户代码页 `0x81000000` U|RX，用户栈页 `0x81001000` U|RW。
- U-mode 访问未映射地址会触发页错误；当前没有处理，直接 panic。

`SYS_WRITE` 只接受 `0x81000000..0x81002000` 的用户指针，避免内核读任意地址。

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
- UART RX 在 IRQ 中读空并回显；TTY 线路规程留到 shell 阶段。

## 目录原则

`sched`、`trap`、`vm`、`syscall` 文件平铺；`arch/riscv/`、`drivers/`、`user/`
承载明确边界，各带 README。后续 TTY/VFS 模块文件超过三个再继续拆。

## 后续

F002 合并进程描述符与内核线程，补按进程页表；F003 家族树。
P2 TTY + shell；P3/P4 VFS + ramfs + virtio 持久文件系统。
