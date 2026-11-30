# Fortuna 使用

P2.2.1 在 QEMU 的 RV32 `virt` 机器上通过 OpenSBI 启动。内核 S-mode，
shell 运行在 U-mode，通过 syscall 读终端和访问只读 ramfs。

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
shell ready
Fortuna user shell (U-mode)
fortuna>
```

`Fortuna user shell (U-mode)` 由用户程序输出，说明 U-mode 和 `SYS_WRITE` 已工作。

## shell 命令

| 命令 | 作用 |
| --- | --- |
| `help` | 列出命令 |
| `echo ...` | 原样打印参数 |
| `uptime` | 打印 10 ms tick 和整秒 |
| `ps` | 列出调度器槽、优先级和状态 |
| `ls` | 列出 ramfs 文件 |
| `cat <path>` | 打印 ramfs 文件，例如 `cat /motd` |
| `clear` | 发送 ANSI 清屏 |

终端支持退格和 Ctrl-C：退格删除当前字符，Ctrl-C 丢弃当前编辑行并回到提示符。
输入行进入 4 行队列；`SYS_READ` 阻塞等待，队列空时每 10 ms 轮询一次。
`ls` 的当前文件是 `/motd`、`/README`、`/hello.txt`；`cat` 单次最多读 128 字节。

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
- U-mode shell 没有 `exec`、`fork`、ELF 加载和第二个用户程序。
- `SYS_READ` 用 10 ms 轮询实现阻塞，不是等待队列。
- VFS 是平铺只读 ramfs，8 个静态节点；没有目录、inode、fd、写和权限。
- 没有 virtio-blk 持久文件系统；文件内容在 `.rodata`。
- 没有重定向、管道、作业控制、信号和前后台。
- U-mode trap frame 仍在用户栈上，依赖 `sstatus.SUM`。
- 没有页错误处理、按进程页表、优先级继承和硬实时最坏延迟统计。
