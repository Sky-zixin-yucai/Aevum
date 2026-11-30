# Fortuna

Fortuna 是 Aevum 的目标 RISC-V 内核，代码在 `src/kernel/fortuna/`。
它从零实现，不复用旧 x86 内核的代码；旧 x86 内核只作为行为对照。

当前是 P2.2.2 + P4.4 + P5.0 + F002.1 + F002.2：

- OpenSBI 以 M-mode 引导，内核在 S-mode、`0x80200000` 运行。
- S-mode trap frame、10 ms 定时器、固定优先级内核线程调度已接通。
- Sv32 页表启用；shell 在 U-mode `0x81000000` 运行，代码两页，栈在
  `0x81002000`。
- `SYS_READ` 阻塞读终端，`SYS_WRITE` 输出，`SYS_EXIT` 退出。
- `SYS_EXEC` 从 VFS 装入 `FEXE` 平铺镜像，跳到第二个 U-mode 程序。
- 每个进程有 8 槽 fd 表，`0/1/2` 预置 TTY stdin/stdout/stderr；P5.0 增加
  `open/read/write/close/seek`，`cat` 和 `write` 改走 fd。
- F002.1 把 `process.c` 链接进内核：16 个静态进程槽，每个进程持有 fd 表并
  绑定一个线程；shell 是 PID 1，`ps` 显示 `PID TID PRI TSTATE PSTATE BLK`，
  `pid` 打印当前 PID。F002.2 让进程状态跟随线程状态，BLK 记录进入 BLOCKED
  的累计次数。
- syscall 还提供 VFS 枚举/读取/覆盖写/创建/追加/截断、块缓存计数、tick、
  线程槽查询、`SYS_GETPID`、`SYS_THREAD_PID`、`SYS_PROC_STATE` 和
  `SYS_PROC_BLOCKS`。
- `vfs.c` 提供 12 个静态节点；`ramfs.c` 注册四个 `.rodata` 文件。
- `fortunafs.c` 解析 virtio-blk 上的 FortunaFS v1 镜像，把根目录注册到
  `/disk`；已有文件可在 size 内覆盖写，P4.4 增加创建空文件、追加/扩展、
  截断和 inode/目录回写，`mkffs.c` 生成 1 MiB 测试盘。
- `block_cache.c` 提供 8 槽写穿缓存，`SYS_BLOCK_STAT`/`cache` 可看计数。
- `drivers/virtio_blk.c` 接通 QEMU `virtio-blk-device` 的 legacy/modern MMIO，
  8 项队列，单次 512 字节扇区读或写。
- F001 进程描述符已经扩展为 F002.1/F002.2：进程持有每进程 fd 表和绑定线程，
  状态跟随调度器的线程状态，已在内核运行；`fork/wait` 和按进程页表仍未开始。

F002 的剩余部分（`fork/wait`、按进程页表）、F003 家族树、P4.5 删除/重命名/
块位图，以及 pipe/重定向/作业控制还没开始。

## 当前文件

```text
src/kernel/fortuna/
├─ main.c
├─ sched.c / sched.h
├─ trap.c / trap.h
├─ sbi.h
├─ vm.c / vm.h
├─ syscall.c / syscall.h
├─ fd.c / fd.h
├─ tty.c / tty.h
├─ vfs.c / vfs.h
├─ ramfs.c / ramfs.h
├─ fortunafs.c / fortunafs.h
├─ block_cache.c / block_cache.h
├─ mkffs.c
├─ process.c / process.h
├─ test_process.c
├─ test_fd.c
├─ Makefile
├─ arch/riscv/
│  ├─ start.S
│  ├─ trap.S
│  ├─ linker.ld
│  └─ README.md
├─ drivers/
│  ├─ uart.c / uart.h
│  ├─ plic.c / plic.h
│  ├─ virtio_blk.c / virtio_blk.h
│  └─ README.md
└─ user/
   ├─ lib.h
   ├─ shell.c
   ├─ exec.c
   ├─ user.ld
   └─ README.md
```

阅读顺序：本页 → [design.md](design.md) → [usage.md](usage.md) → [任务记录](../kernel/fortuna-tasks.md)。
