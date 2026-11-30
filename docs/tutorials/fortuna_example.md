# Fortuna 示例

当前最小端到端示例是 P1 的 U-mode 系统调用：

```bash
cd src/kernel/fortuna
make
make run
```

预期输出开头：

```text
Fortuna S-mode boot
threads ready
user hello
```

`user hello` 来自 `0x81000000` 的 U-mode 程序。它把字符串地址和长度放进
`a0/a1`、调用号 `1` 放进 `a7`，执行 `ecall`；`trap_handler()` 识别
`scause=8`，`sepc += 4`，`syscall_dispatch()` 校验用户指针后用 UART 输出。

随后持续输出 `H` 和 `L`：高优先级 `H` 每 10 tick 打印一次，低优先级 `L`
每 5 tick 打印一次，两者都靠定时阻塞让出 CPU，定时器负责唤醒和抢占。

用户程序最后用 `SYS_EXIT=2` 退出，线程转 ZOMBIE，调度器回到内核线程。

从终端输入一个字符，会回显 `[x]`，说明 UART RX 中断在开启 `satp` 后仍然工作：

```text
[x]
```

启动路径：OpenSBI → `arch/riscv/start.S` → `main.c` → `vm.c` → `sched.c` →
`trap.S` → `trap.c` / `syscall.c` / `drivers/uart.c` / `drivers/plic.c`。

F001 的 host 单测仍然保留：

```bash
make test
```

输出：

```text
fortuna process tests: OK
```

TTY shell、文件系统、管道和作业控制要等后续阶段。
