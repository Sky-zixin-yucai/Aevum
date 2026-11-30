# Fortuna 设计

Fortuna 的目标是一个能在 RISC-V 上从零启动、再演进到 U-mode 用户进程和文件系统的内核。
当前完成 P2.2.2 + P4.1：shell 在 U-mode，补了 `SYS_READ`、只读 VFS syscall、
最小用户库和 `SYS_EXEC`；`exec` 从 ramfs 装入第二个 U-mode 程序。
P4.1 在 `drivers/virtio_blk.c` 接通 QEMU virtio-blk MMIO，能按扇区读盘，
但还没有持久文件系统。

## P2.2.2 边界

P2.2.2 做五件事：

- `user/shell.c` 是 U-mode shell，链接在 `0x81000000`，不链接 libc。
- `user/lib.h` 是 header-only 用户库，只有 syscall 包装。
- `SYS_READ` 阻塞读终端；`SYS_WRITE` 输出；`SYS_EXIT` 退出。
- `SYS_EXEC` 接受 `FEXE` + 平铺 RV32 正文，装入用户代码页并重设 trap frame。
- 第二个用户程序 `user/exec.c` 链接在 `0x81000004`，编译成二进制后嵌进 ramfs。

P2.2.2 不做：

- ELF 加载器、参数/环境、`fork`、`wait`、文件描述符。
- 重定向、管道、信号、作业控制。
- 独立内核 trap 栈；U-mode trap frame 仍在用户栈。
- virtio-blk 持久文件系统和可写 VFS。

## U-mode shell 与用户库

- 编译 `user/shell.c`，用 `llvm-objcopy` 把 `.text/.rodata` 改名为
  `.user.text/.user.rodata`，链接到 `.user` 段 `0x81000000`。
- 用户栈 `0x81001000..0x81002000`，4 KiB。
- `user/lib.h` 提供 `syscall3`、`user_write/user_puts/user_read/user_exit/user_exec`。
- shell 只使用栈上 `line[128]`、`name[24]`、`buf[128]`。
- 命令：`help/echo/uptime/ps/ls/cat/exec/clear`。

## 阻塞 read

`SYS_READ` 调 `tty_read_line()`：

- 队列有行：复制到用户缓冲，返回长度。
- 队列空：当前线程 `BLOCKED`，`thread_sleep(1)`，每 10 ms 轮询。
- Ctrl-C：返回 `-1`，shell 重新打印提示符。

`thread_sleep()` 在 `wait_interrupt()` 中重新打开 `sstatus.SIE`。trap 入口默认
关闭 SIE，如果不打开，`wfi` 等不到定时器和 UART，shell 会永久卡住。
阻塞期间调度器可切到 idle；定时器或 UART 到达后，用户线程恢复并继续原 syscall。
这条路径仍把内核 C 栈放在用户栈上，是 P2.2.2 的临时边界，后续换独立内核 trap 栈。

## exec

`user/exec.c` 用 `user.ld` 链接到 `0x81000004`，`user_entry` 放在 `.user_entry`
第一段。构建时：

1. 链接成 `exec.elf`，入口 `0x81000004`。
2. `llvm-objcopy -O binary` 得到正文。
3. 前面加 4 字节 `FEXE` 头。
4. `xxd -i` 生成 C 数组，编进内核 `.rodata`，由 `ramfs_init()` 注册为 `/exec`。

`SYS_EXEC`：

- 校验路径和 `FEXE` 头；失败返回 -1。
- 文件必须不大于 4 KiB 用户代码页。
- `vm_user_code_writable()` 把代码页临时设为 U|RW，清页并把正文拷到 `0x81000004`。
- `vm_user_code_executable()` 恢复 U|RX，执行 `sfence.vma` 和 `fence.i`。
- 清零 trap frame 的通用寄存器，`sepc=0x81000004`，`sstatus=SPIE|SUM`。
- `sret` 到新程序；成功不返回。第二个程序调用 `SYS_EXIT`，之后只剩 idle。

这是最小加载器，不是 POSIX ELF `execve`：没有 argv/envp，没有新地址空间，
没有 `fork`，也没有 shell 重新拉起。

## virtio-blk（P4.1）

`drivers/virtio_blk.c` 是 VFS 持久层的硬件底座，不直接解析文件。

- QEMU `virt` 有 8 个 virtio MMIO 槽，基址 `0x10001000 + i*0x1000`；
  扫描 magic `0x74726976`、version 1/2、device id 2。
- legacy 用 `GuestPageSize=0x028`、`QueueNum=0x038`、`QueueAlign=0x03c`、
  `QueuePFN=0x040`；used ring 对齐到 4 KiB，放在 `queue_mem + 4096`。
- modern 用 `QueueReady=0x044`、desc `0x080/0x084`、avail `0x090/0x094`、
  used `0x0a0/0x0a4`；协商高 32 位的 `VIRTIO_F_VERSION_1`。
- 两种路径都是 8 项 split queue、4 KiB 对齐；请求是 16 字节头 + 512 字节
  数据 + 1 字节状态，共 3 个描述符，`fence` 后写 `QueueNotify`。
- 完成靠轮询 used ring，超时 2,000,000 个 `rdtime` 单位；收到 used 后写
  `InterruptACK`，不依赖设备中断。
- `main.c` 在 `vm_enable()` 前调用 `probe_block_device()`，读扇区 0；
  无设备时静默跳过。`make disk` 生成 1 MiB 测试盘，`make run-disk` 挂载。

这是最小读路径：没有写请求、散列描述符链、DMA 缓存维护、块缓存、
分区扫描和文件系统；`ramfs` 仍独立存在。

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
| 11 | `SYS_EXEC` | `a0=路径` | 成功不返回；失败 -1 |

所有用户指针限定在 `0x81000000..0x81002000`；路径扫描也在同一范围。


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
P4 virtio-blk 持久 FS；P5 重定向、管道、信号、作业控制。
在持久 FS 之前，`exec` 仍从 `.rodata` 里的 `/exec` 装入，shell 退出后不会重启。
