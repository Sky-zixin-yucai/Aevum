# Fortuna 架构

Fortuna 是目标 RISC-V 的新内核，代码在 `src/kernel/fortuna/`。它从零实现，
旧 x86 内核在 `src/kernel/host/console/robot/`，只作为行为和测试对照。

当前 P0 是 S-mode 内核，不是 U-mode 用户进程模型：

```text
src/kernel/fortuna/
├─ main.c           # 建立 idle/L/H 内核线程，启动定时器
├─ sched.c / sched.h # 静态线程表、32 级优先级、抢占、阻塞唤醒
├─ trap.c / trap.h  # S-mode trap 分派、SBI 定时器、PLIC 外部中断
├─ sbi.h            # SBI time 调用、rdtime
├─ process.c / .h    # F001，host 单测，不链接内核
├─ arch/riscv/
│  ├─ start.S       # 设置栈、清 BSS、跳 main
│  ├─ trap.S        # 保存 x1..x31/sepc/sstatus，支持换栈
│  ├─ linker.ld     # 内核 0x80200000，16 KiB 启动栈
│  └─ README.md
└─ drivers/
   ├─ uart.c / .h    # 16550 输出 + RX 中断回显
   ├─ plic.c / .h    # PLIC context 1，UART0 IRQ 10
   └─ README.md
```

## 启动路径

1. OpenSBI 在 M-mode 初始化，跳到 `0x80200000` 的 S-mode `_start`。
2. `_start` 设置 `sp=stack_top`，清 BSS，`call main`。
3. `main` 初始化线程表、`stvec`、PLIC、UART RX，建立 idle/L/H 线程。
4. 主线程 `thread_exit()`，定时器开始驱动抢占。
5. S-mode trap 保存完整 trap frame；`trap_handler()` 处理定时器/软件中断/外部中断，
   需要调度时切换到下一个线程的 frame，`sret` 恢复。

## 调度

- 4 个静态线程槽，4 KiB 栈，无堆。
- 32 级优先级；选最高优先级 `READY`，同优先级按槽号。
- 定时器 10 ms 一次，`sched_tick()` 唤醒到期阻塞线程并请求重调度。
- 软件中断用于主动 `yield/sleep/exit`；当前用 `sip.SSIP`，不用 S-mode `ecall`。
- 没有优先级继承、时间片、EDF 和硬实时统计。

## 中断

- 定时器走 SBI `set_timer`，10 MHz 时基，10 ms 周期。
- UART0 IRQ 10 走 PLIC context 1；claim 后读空 RX FIFO，再 complete。
- UART 当前在 IRQ 里直接回显 `[字符]`，还不是 TTY 线路规程。

## 还没接

- U-mode、Sv32、页表、syscall、ELF 加载。
- F001 进程描述符与内核线程的统一。
- TTY、shell、文件系统、管道、信号、作业控制。
- 优先级继承、硬实时最坏延迟测量。

Fortuna 不参与 Web 展示和订阅链路。旧 x86 内核仍是另一条独立内核线。
