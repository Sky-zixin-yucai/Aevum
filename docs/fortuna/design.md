# Fortuna 设计

Fortuna 的目标是一个能在 RISC-V 上从零启动、再演进到 U-mode 用户进程和文件系统的内核。
当前先完成 P0：S-mode 启动、trap、定时抢占、固定优先级内核线程和 UART 中断。
旧 x86 内核只作行为参考，不把代码搬进来。

## P0 边界

P0 做五件事：

- OpenSBI 把内核以 S-mode 引导到 `0x80200000`。
- 保存 S-mode trap frame，处理定时器、软件中断和 PLIC 外部中断。
- 10 ms 定时器驱动抢占，32 级优先级选最高 `READY` 线程。
- 4 个静态内核线程、4 KiB 栈、idle、定时阻塞和唤醒。
- UART0 IRQ 10 通过 PLIC 接收，当前回显字符。

P0 不做：

- U-mode、Sv32、页表、syscall、ELF 加载。
- F001 进程描述符和内核线程的合并。
- 优先级继承、硬实时最坏延迟统计。
- TTY、shell、文件系统、管道、信号、作业控制。

当前 `sched.c` 使用内核线程描述符；F001 `process.c` 只在 host 单测，不链接内核。
这是过渡状态，F002 会把两者合并，但不在 P0 里提前塞半成品字段。

## trap 与调度

`trap.S` 在栈上保存 `x1..x31 / sepc / sstatus`，一帧 144 字节。
`trap_handler()` 处理定时器/软件中断/外部中断，返回下一个要恢复的 frame。
需要切换时，当前线程保存 frame 指针，`sret` 恢复目标线程的 frame 和栈。

软件中断用 `sip.SSIP` 触发主动 yield/sleep/exit，不使用 S-mode `ecall`；
S-mode `ecall` 留给 SBI，不能拿来当调度入口。

## 中断

- 定时器用 SBI `set_timer`，QEMU `virt` 时基 10 MHz，10 ms 一次。
- PLIC 用 S-mode context 1，UART0 IRQ 10。
- UART RX 在 IRQ 中读空并回显；TTY 线路规程留到 shell 阶段。

## 目录原则

`sched`、`trap` 文件平铺；`arch/riscv/` 和 `drivers/` 承载明确硬件边界，各带 README。
后续 TTY/VFS 模块文件超过三个再继续拆目录。

## 后续

F002 合并进程描述符与内核线程，补上下文切换入口；F003 家族树。
P1 接 U-mode/Sv32/syscall；P2 TTY + shell；P3/P4 VFS + ramfs + virtio 持久文件系统。
