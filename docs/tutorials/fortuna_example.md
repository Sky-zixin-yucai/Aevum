# Fortuna 示例

当前最小端到端示例是 P0 的 S-mode 启动和定时抢占：

```bash
cd src/kernel/fortuna
make
make run
```

预期输出开头：

```text
Fortuna S-mode boot
threads ready
```

随后持续输出 `H` 和 `L`。高优先级 `H` 每 10 tick 打印一次，低优先级 `L`
每 5 tick 打印一次；两者都靠定时阻塞让出 CPU，定时器负责唤醒和抢占。

从终端输入一个字符，会回显 `[x]`，说明 UART RX 中断和 PLIC 路径通了：

```text
[x]
```

启动路径：OpenSBI → `arch/riscv/start.S` → `main.c` → `sched.c` → `trap.S` →
`trap.c` / `drivers/uart.c` / `drivers/plic.c`。

F001 的 host 单测仍然保留：

```bash
make test
```

输出：

```text
fortuna process tests: OK
```

U-mode shell、文件系统、管道和作业控制要等后续阶段。
