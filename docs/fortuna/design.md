# Fortuna 设计

Fortuna 的目标是一个能在 RISC-V 上从零启动、再演进到 U-mode 用户进程和文件系统的内核。
当前完成 P3.1：P2.1 的 shell 上，加第一层只读 VFS/ramfs。

## P3.1 边界

P3.1 做四件事：

- `vfs.c` 维护 8 个静态节点，平铺精确匹配，不分配堆。
- `ramfs.c` 注册 `/motd`、`/README`、`/hello.txt`，内容在 `.rodata`。
- shell 增加 `ls` 和 `cat <path>`。
- 节点表在启动时初始化，生命周期到关机。

P3.1 不做：

- 目录、inode、fd、open/read/write、权限和路径分隔。
- 可写文件、块分配、缓存和持久化。
- virtio-blk 驱动和真正的磁盘格式。
- U-mode shell、`SYS_READ/exec`、重定向、管道、作业控制。

## VFS 语义

- 名称为平铺字符串，注册时去掉前导 `/`，最长 23 字符。
- 只允许精确匹配；`vfs_lookup("/motd")` 和 `vfs_lookup("motd")` 等价。
- `vfs_register()` 拒绝空指针、重名、超长和节点表满。
- `vfs_node.data` 指向静态只读内存，`size` 是有效字节数，不要求 NUL 结尾。
- `ls` 打印 `/` 加节点名和字节数；`cat` 按 size 逐字节输出。

这不是 POSIX 文件系统；它是把 VFS 接口和 ramfs 后端分开的第一刀。后续
P4 接 virtio-blk 时，节点表可以替换成磁盘 inode 缓存，`ls/cat` 不需要重写。

## shell

shell 是内核线程，不是用户进程：

- 提示符 `fortuna> `。
- `help`、`echo`、`uptime`、`ps`、`ls`、`cat`、`clear` 七个内建命令。
- `ps` 读调度器槽，显示 ID、优先级、状态；不读取 F001 进程表。
- 未知命令输出 `sh: <cmd>: not found`。

这么做的原因是 P1 只有固定地址的 U-mode 程序和 `write/exit`；在 `SYS_READ`
和 `exec` 之前，先把 TTY、命令解析和只读 VFS 跑通。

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

`sched`、`trap`、`vm`、`syscall`、`tty`、`shell`、`vfs`、`ramfs` 文件平铺；
`arch/riscv/`、`drivers/`、`user/` 承载明确边界，各带 README。
后续 VFS 目录文件超过三个再拆。

## 后续

F002 合并进程描述符与内核线程，补按进程页表；F003 家族树。
P2.2 把 shell 迁到 U-mode，补 `SYS_READ`/`exec`。
P4 virtio-blk 持久 FS；P5 重定向、管道、信号、作业控制。
