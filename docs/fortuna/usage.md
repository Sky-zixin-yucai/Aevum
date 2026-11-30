# Fortuna 使用

P1 在 QEMU 的 RV32 `virt` 机器上通过 OpenSBI 启动，内核 S-mode，第一个程序 U-mode。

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
user hello
```

`user hello` 来自 U-mode 程序的 `SYS_WRITE`。随后持续输出 `H` 和 `L`，
表示高、低优先级内核线程在定时抢占下交替运行。终端输入字符会回显 `[x]`。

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
- 只有一个地址固定的 U-mode 程序；syscall 只有 `write/exit`。
- U-mode trap frame 落在用户栈上，靠 `sstatus.SUM` 访问。
- 调度器用内核线程描述符，还不是 F001 进程描述符；没有按进程页表。
- 没有页错误处理、ELF 加载、TTY、文件系统、shell。
- 没有优先级继承和硬实时最坏延迟统计。
