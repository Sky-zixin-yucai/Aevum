# Fortuna 使用

P3.1 在 QEMU 的 RV32 `virt` 机器上通过 OpenSBI 启动。内核 S-mode，启动时跑一个
U-mode 程序，然后进入串口 shell，shell 可以查看只读 ramfs。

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
user hello
Fortuna shell
fortuna>
```

`user hello` 来自 U-mode 程序的 `SYS_WRITE`，随后用户线程退出，调度器进入
`fortuna>`。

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
输入行进入 4 行队列，shell 每 10 ms 取一行；目前还没有管道、重定向和作业控制。

`ls` 的当前文件是 `/motd`、`/README`、`/hello.txt`；`cat` 只读平铺路径，
没有目录和写操作。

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
- shell 是内核线程，不是 U-mode 用户进程；没有 `SYS_READ`、`exec`、管道和重定向。
- VFS 是平铺只读 ramfs，8 个静态节点；没有目录、inode、fd、写和权限。
- 没有 virtio-blk 持久文件系统；文件内容在 `.rodata`。
- `tty_read_line` 每 10 ms 轮询，不是阻塞等待队列。
- 只有一个地址固定的 U-mode 程序；syscall 只有 `write/exit`。
- 调度器用内核线程描述符，还不是 F001 进程描述符；没有按进程页表。
- 没有文件系统、页错误处理、ELF 加载、优先级继承和硬实时最坏延迟统计。
