# Fortuna 架构

Fortuna 是目标 RISC-V 的新内核，代码在 `src/kernel/fortuna/`。它从零实现，
旧 x86 内核在 `src/kernel/host/console/robot/`，只作为行为和测试对照。

当前 P1 是 S-mode 内核 + 第一个 U-mode 程序 + Sv32：

```text
src/kernel/fortuna/
├─ main.c            # 建立 idle/L/H 内核线程和第一个用户线程
├─ sched.c / sched.h  # 静态线程表、32 级优先级、抢占、阻塞唤醒
├─ trap.c / trap.h    # trap 分派、SBI 定时器、PLIC、U-mode ecall
├─ sbi.h              # SBI time 调用、rdtime
├─ vm.c / vm.h        # Sv32 根页表、用户页表项、satp
├─ syscall.c / .h      # SYS_WRITE / SYS_EXIT
├─ process.c / .h      # F001，host 单测，不链接内核
├─ arch/riscv/
│  ├─ start.S         # 设置栈、清 BSS、跳 main
│  ├─ trap.S          # 保存 x1..x31/sepc/sstatus，支持换栈
│  ├─ linker.ld       # 内核 0x80200000，用户代码 0x81000000，用户栈 0x81001000
│  └─ README.md
├─ drivers/
│  ├─ uart.c / .h      # 16550 输出 + RX 中断回显
│  ├─ plic.c / .h      # PLIC context 1，UART0 IRQ 10
│  └─ README.md
└─ user/
   ├─ init.S           # U-mode 程序
   └─ README.md
```

## 启动路径

1. OpenSBI 在 M-mode 初始化，跳到 `0x80200000` 的 S-mode `_start`。
2. `_start` 设置 `sp=stack_top`，清 BSS，`call main`。
3. `main` 初始化线程表、Sv32 页表、`stvec`、PLIC、UART RX。
4. 建立 idle/L/H 内核线程和 `0x81000000` 的 U-mode 线程，启用 `satp`。
5. 主线程 `thread_exit()`，调度器先跑 U-mode 线程。
6. U-mode 线程 `ecall` 进 `trap_handler()`，`SYS_WRITE` 打印 `user hello`，
   `SYS_EXIT` 把线程置 ZOMBIE，调度器回到 H/L 内核线程。

## Sv32

- 根页表 `root_pt[1024]` 和二级表 `user_l1[1024]` 在 BSS，4 KiB 对齐。
- `0x0c000000` PLIC、`0x10000000` UART 用 4 MiB 大页映射，S-mode RW。
- `0x80000000` 内核用 4 MiB 大页映射，S-mode RWX。
- `0x81000000` 用二级表：代码页 U|RX，用户栈页 U|RW。
- `satp` 使用 Sv32，ASID 0；`vm_enable()` 后 `sfence.vma`。
- 当前没有页错误处理，也没有每进程页表。

## trap 与调度

`trap.S` 在栈上保存 `x1..x31 / sepc / sstatus`，一帧 144 字节。
`trap_handler()` 处理定时器/软件中断/外部中断，以及 U-mode 的 `ecall`。
需要切换时，当前线程保存 frame 指针，`sret` 恢复目标线程的 frame 和栈。

软件中断用 `sip.SSIP` 触发主动 yield/sleep/exit；S-mode `ecall` 留给 SBI。

U-mode trap frame 当前落在用户栈上，靠 `sstatus.SUM` 让 S-mode 访问；
还没有用 `sscratch` 切换到内核 trap 栈。

## 中断

- 定时器用 SBI `set_timer`，QEMU `virt` 时基 10 MHz，10 ms 一次。
- PLIC 用 S-mode context 1，UART0 IRQ 10。
- UART RX 在 IRQ 中读空并回显；TTY 线路规程留到 shell 阶段。

## 还没接

- F001 进程描述符与内核线程统一，按进程页表。
- 页错误处理、ELF 加载、`fork/exec`、多用户进程。
- TTY、shell、文件系统、管道、信号、作业控制。
- 优先级继承、硬实时最坏延迟测量。

Fortuna 不参与 Web 展示和订阅链路。旧 x86 内核仍是另一条独立内核线。
