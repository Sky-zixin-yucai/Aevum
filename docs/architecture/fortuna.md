# Fortuna 架构

Fortuna 是目标 RISC-V 的新内核，代码在 `src/kernel/fortuna/`。它从零实现，
旧 x86 内核在 `src/kernel/host/console/robot/`，只作为行为和测试对照。

当前 P3.1 是 S-mode 内核 + 第一个 U-mode 程序 + 串口 shell + 只读 ramfs：

```text
src/kernel/fortuna/
├─ main.c            # 建立 idle/shell 内核线程和第一个用户线程
├─ sched.c / sched.h  # 静态线程表、32 级优先级、抢占、阻塞唤醒
├─ trap.c / trap.h    # trap 分派、SBI 定时器、PLIC、U-mode ecall
├─ sbi.h              # SBI time 调用、rdtime
├─ vm.c / vm.h        # Sv32 根页表、用户页表项、satp
├─ syscall.c / .h      # SYS_WRITE / SYS_EXIT
├─ tty.c / tty.h      # 编辑行、回显、退格、Ctrl-C、4 行输入队列
├─ shell.c / shell.h  # 内核 shell 线程
├─ vfs.c / vfs.h      # 平铺只读节点表
├─ ramfs.c / ramfs.h  # .rodata 文件注册
├─ process.c / .h      # F001，host 单测，不链接内核
├─ arch/riscv/
│  ├─ start.S         # 设置栈、清 BSS、跳 main
│  ├─ trap.S          # 保存 x1..x31/sepc/sstatus，支持换栈
│  ├─ linker.ld       # 内核 0x80200000，用户代码 0x81000000，用户栈 0x81001000
│  └─ README.md
├─ drivers/
│  ├─ uart.c / .h      # 16550 输出；RX 交给 tty
│  ├─ plic.c / .h      # PLIC context 1，UART0 IRQ 10
│  └─ README.md
└─ user/
   ├─ init.S           # U-mode 程序
   └─ README.md
```

## 启动路径

1. OpenSBI 在 M-mode 初始化，跳到 `0x80200000` 的 S-mode `_start`。
2. `_start` 设置 `sp=stack_top`，清 BSS，`call main`。
3. `main` 初始化线程表、Sv32 页表、`stvec`、PLIC、TTY、ramfs、UART RX。
4. 建立 idle、shell（优先级 4）和 `0x81000000` 的 U-mode 线程（优先级 7），
   启用 `satp`。
5. 主线程 `thread_exit()`，调度器先跑 U-mode 程序。
6. U-mode 程序 `SYS_WRITE` 输出 `user hello`，`SYS_EXIT` 转 ZOMBIE。
7. shell 线程拿到 CPU，打印提示符并轮询 `tty_read_line()`。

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

## 终端

- UART RX 中断读空 FIFO，每个字符交给 `tty_input()`。
- `tty_input()` 维护当前编辑行：可打印字符回显，退格发 `\b \b`，
  Ctrl-C 丢弃编辑行并置中断标志。
- 回车把编辑行拷进 4 行环形队列；队列满时响铃并丢弃这一行。
- `tty_read_line()` 由 shell 线程调用，队列空时 `thread_sleep(1)`，每 10 ms 轮询。
- shell 是内核线程，解析 `help / echo / uptime / ps / ls / cat / clear`。

## VFS 与 ramfs

- `vfs.c` 维护 8 个静态 `vfs_node`，节点名不超过 24 字节，不分配堆。
- `vfs_register()` 去掉前导 `/`，拒绝重名和超长名字。
- `vfs_lookup()` 只做平铺精确匹配；没有目录、inode、fd、权限和写。
- `ramfs_init()` 注册 `/motd`、`/README`、`/hello.txt`，内容在内核 `.rodata`。
- `ls` 遍历节点表；`cat <path>` 把节点数据按 size 输出。
- 这一层是 VFS 的第一层；virtio-blk 持久层还没接。

## 中断

- 定时器用 SBI `set_timer`，QEMU `virt` 时基 10 MHz，10 ms 一次。
- PLIC 用 S-mode context 1，UART0 IRQ 10。
- UART RX 只做输入，不再直接回显方括号。

## 还没接

- shell 迁到 U-mode：`SYS_READ`、最小用户库、`exec`。
- F001 进程描述符与内核线程统一，按进程页表。
- 页错误处理、ELF 加载、多用户进程。
- 重定向、管道、信号、作业控制。
- virtio-blk 持久文件系统和可写 VFS。
- 优先级继承、硬实时最坏延迟测量。

Fortuna 不参与 Web 展示和订阅链路。旧 x86 内核仍是另一条独立内核线。
