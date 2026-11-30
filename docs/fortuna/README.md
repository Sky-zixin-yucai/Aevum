# Fortuna

Fortuna 是 Aevum 的目标 RISC-V 内核，代码在 `src/kernel/fortuna/`。
它从零实现，不复用旧 x86 内核的代码；旧 x86 内核只作为行为对照。

当前是 P2.2.2 + P4.2：

- OpenSBI 以 M-mode 引导，内核在 S-mode、`0x80200000` 运行。
- S-mode trap frame、10 ms 定时器、固定优先级内核线程调度已接通。
- Sv32 页表启用；shell 在 U-mode `0x81000000` 运行。
- `SYS_READ` 阻塞读终端，`SYS_WRITE` 输出，`SYS_EXIT` 退出。
- `SYS_EXEC` 从 VFS 装入 `FEXE` 平铺镜像，跳到第二个 U-mode 程序。
- syscall 还提供 VFS 枚举/读取、tick 和线程槽查询。
- `vfs.c` 提供 12 个静态节点；`ramfs.c` 注册四个 `.rodata` 文件。
- `fortunafs.c` 解析 virtio-blk 上的只读 FortunaFS v1 镜像，把根目录注册到
  `/disk`；`mkffs.c` 生成 1 MiB 测试盘。
- `drivers/virtio_blk.c` 接通 QEMU `virtio-blk-device` 的 legacy/modern MMIO，
  8 项队列，单次 512 字节扇区读。
- F001 进程描述符代码保留在树内，但只在 host 单测，不链接进内核。

F002 进程上下文、F003 家族树、P5 重定向/管道/作业控制还没开始。

## 当前文件

```text
src/kernel/fortuna/
├─ main.c
├─ sched.c / sched.h
├─ trap.c / trap.h
├─ sbi.h
├─ vm.c / vm.h
├─ syscall.c / syscall.h
├─ tty.c / tty.h
├─ vfs.c / vfs.h
├─ ramfs.c / ramfs.h
├─ fortunafs.c / fortunafs.h
├─ mkffs.c
├─ process.c / process.h
├─ test_process.c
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
