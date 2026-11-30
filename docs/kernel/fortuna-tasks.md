# Fortuna 任务记录

Fortuna 是目标 RISC-V 的新内核，任务编号从 F001 开始。
旧 x86 内核只作为行为对照，不进入 Fortuna 的代码路径。

## P0 S-mode 启动、trap、定时抢占、UART 中断

状态：已完成（QEMU `virt` + OpenSBI）。

实现：

- `arch/riscv/start.S`
- `arch/riscv/trap.S`
- `arch/riscv/linker.ld`
- `trap.c` / `trap.h`
- `sbi.h`
- `sched.c` / `sched.h`
- `drivers/uart.c` / `drivers/uart.h`
- `drivers/plic.c` / `drivers/plic.h`

范围：

- OpenSBI 以 M-mode 引导，内核在 S-mode、`0x80200000` 运行。
- S-mode trap frame：`x1..x31 / sepc / sstatus`，144 字节。
- 4 个静态内核线程、4 KiB 栈、32 级优先级、定时抢占和 idle。
- 10 ms 定时器，SBI `set_timer`；软件中断用于主动 yield/sleep/exit。
- UART0 IRQ 10 通过 PLIC context 1 接收，当前回显 `[字符]`。
- 高优先级 `H`、低优先级 `L` 线程按定时阻塞交替输出。

不在 P0：

- U-mode、Sv32、页表、syscall、ELF 加载。
- F001 进程描述符与内核线程统一。
- 优先级继承、硬实时最坏延迟统计。
- TTY、shell、文件系统、管道、信号、作业控制。

验收：

```bash
cd src/kernel/fortuna
make
make run
```

输出开头：

```text
Fortuna S-mode boot
threads ready
```

随后持续看到 `H/L`；输入字符回显 `[x]`。

## P1 Sv32、U-mode、第一个 syscall

状态：已完成（QEMU `virt` + OpenSBI）。

实现：

- `vm.c` / `vm.h`
- `syscall.c` / `syscall.h`
- `user/init.S` / `user/README.md`
- `arch/riscv/linker.ld` 的 `.user` / `.user_stack`
- `trap.c` 的 U-mode `ecall` 分支
- `sched.c` 的 `thread_create_user()` / `sched_exit_current()`
- `main.c` 建立用户线程

范围：

- Sv32 根页表：内核 4 MiB 大页、PLIC/UART 大页、用户代码页和用户栈页。
- 用户代码 `0x81000000`，用户栈 `0x81001000..0x81002000`。
- `sstatus.SPP=0` 进入 U-mode；`sstatus.SUM` 允许 S-mode 访问用户页。
- `ecall from U-mode`：`a7` 调用号，`a0/a1` 参数，`sepc += 4`。
- `SYS_WRITE=1`、`SYS_EXIT=2`；用户指针限定在用户页范围。
- 用户线程优先级 7；exit 后调度器回到 H/L。

不在 P1：

- 页错误处理、按进程页表、ELF 加载、`fork/exec`。
- 独立内核 trap 栈（当前 trap frame 在用户栈，依赖 `SUM`）。
- TTY、文件系统、shell、管道、信号、作业控制。
- F001 与内核线程合并。

验收：

```bash
cd src/kernel/fortuna
make
timeout 5s qemu-system-riscv32 -machine virt -m 128M -nographic \
  -bios default -kernel build/rv32/kernel.elf
```

输出开头：

```text
Fortuna S-mode boot
threads ready
user hello
```

随后持续看到 `H/L`；输入字符回显 `[x]`。


## F001 进程描述符、存放、状态、当前进程状态

状态：已恢复；当前仅 host 单测，不链接进内核。

实现：

- `types.h`（新增 `u64` 供 SBI 时间使用）
- `process.h`
- `process.c`
- `test_process.c`

范围：

- 16 个静态进程描述符槽，无堆分配。
- `process_alloc()` 线性找第一个 `UNUSED`，分配新 PID，初始状态 `NEW`。
- 进程状态：`UNUSED / NEW / READY / RUNNING / BLOCKED / ZOMBIE`。
- `process_set_state()` 校验最小状态迁移。
- `process_set_current()` 只换当前指针，不做上下文切换。
- `process_release()` 回收非当前描述符。

不在 F001：

- 上下文、父子关系、调度、地址空间、文件表、信号、并发保护。

验收：

```bash
make test
```

输出：

```text
fortuna process tests: OK
```

## 后续

- F002 进程上下文：把 F001 描述符和内核线程合并，补切换入口。
- F003 进程家族树：parent/children、init、回收关系。
- 按进程页表、页错误处理、ELF 加载、`fork/exec`。
- P2 TTY + POSIX-like shell。
- P3 VFS + ramfs；P4 virtio-blk 持久文件系统。
