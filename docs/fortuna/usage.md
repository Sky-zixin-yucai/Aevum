# Fortuna 使用

P0 在 QEMU 的 RV32 `virt` 机器上通过 OpenSBI 启动，内核运行在 S-mode。

## 构建与启动

```bash
cd src/kernel/fortuna
make
make run
```

等价启动命令：

```bash
qemu-system-riscv32 -machine virt -m 128M -nographic -bios default \
  -kernel build/rv32/kernel.elf
```

预期输出开头：

```text
Fortuna S-mode boot
threads ready
```

随后持续输出 `H` 和 `L`，表示高、低优先级线程在定时抢占下交替运行。
终端输入一个字符，会看到 `[x]` 回显，表示 UART RX 中断和 PLIC 路径通了。

`make run` 会一直运行，用 `Ctrl-A X` 或外部 `timeout` 退出。

## F001 单测

```bash
make test
```

预期输出：

```text
fortuna process tests: OK
```

Windows 下用 WSL：

```powershell
wsl -d kali-linux -- bash -lc 'cd /mnt/d/Aevum/src/kernel/fortuna && make test'
```

`build/` 是本地产物，已由 `.gitignore` 挡掉。验证后可以 `make clean` 删除。

## 边界

- 只有 QEMU `virt` 这一条验收路径，没有实体 RV32 板。
- 内核是 S-mode，但还没有 U-mode、Sv32、syscall。
- 调度器用的是内核线程描述符，还不是 F001 进程描述符。
- 没有优先级继承、硬实时延迟统计、TTY、文件系统和 shell。
