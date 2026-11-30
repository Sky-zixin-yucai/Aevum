# Fortuna 使用

P2.2.2 + P4.1 在 QEMU 的 RV32 `virt` 机器上通过 OpenSBI 启动。内核 S-mode，
shell 运行在 U-mode，通过 syscall 读终端、访问只读 ramfs，并能用 `exec`
装入第二个 U-mode 程序；带盘启动时 virtio-blk 读扇区 0 做硬件探针。

## 构建与启动

```bash
cd src/kernel/fortuna
make
make run
make disk       # 生成 build/rv32/disk.img
make run-disk   # 挂 virtio-blk 启动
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

## virtio-blk 探针

`make disk` 生成 1 MiB 的 `build/rv32/disk.img`，偏移 0 写入
`FORTUNA-P4 sector 0\n`。`make run-disk` 用
`-drive file=build/rv32/disk.img,if=none,format=raw,id=hd0` 和
`-device virtio-blk-device,drive=hd0` 挂盘。预期多出：

```text
virtio-blk: base 0x10008000 v1 sectors 2048
virtio-blk: sector 0: FORTUNA-P4 sector 0
```

QEMU 默认走 legacy MMIO，打印 `v1`；加
`-global virtio-mmio.force-legacy=false` 走 modern，打印 `v2`。两种路径都只读
扇区 0，不挂文件系统。没有 virtio-blk 设备时内核静默跳过探针。

## shell 命令

| 命令 | 作用 |
| --- | --- |
| `help` | 列出命令 |
| `echo ...` | 原样打印参数 |
| `uptime` | 打印 10 ms tick 和整秒 |
| `ps` | 列出调度器槽、优先级和状态 |
| `ls` | 列出 ramfs 文件 |
| `cat <path>` | 打印 ramfs 文件，例如 `cat /motd` |
| `exec <path>` | 用 `FEXE` 镜像替换当前 shell，例如 `exec /exec` |
| `clear` | 发送 ANSI 清屏 |

终端支持退格和 Ctrl-C：退格删除当前字符，Ctrl-C 丢弃当前编辑行并回到提示符。
输入行进入 4 行队列；`SYS_READ` 阻塞等待，队列空时每 10 ms 轮询一次。
`ls` 的当前文件是 `/motd`、`/README`、`/hello.txt`、`/exec`；`cat` 单次最多读 128 字节。
`exec /exec` 会跳到第二个 U-mode 程序；它打印

```text
exec: U-mode program from ramfs
```

然后调用 `SYS_EXIT`，之后只剩 idle，不会回到 shell。`exec /nope` 和
`exec /motd` 会打印 `exec: failed: ...`，因为路径不存在或缺少 `FEXE` 头。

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
- `SYS_EXEC` 只支持 `FEXE` + 平铺 RV32 镜像，不是 ELF 加载器；没有参数和环境。
- 成功 exec 会替换 shell；第二个程序退出后没有 shell 重新拉起。
- 没有 `fork`、`wait`、文件描述符、信号和作业控制。
- `SYS_READ` 用 10 ms 轮询实现阻塞，不是等待队列。
- VFS 是平铺只读 ramfs，8 个静态节点；没有目录、inode、fd、写和权限。
- virtio-blk 只做单扇区读和启动探针，没有持久文件系统、写请求和块缓存；文件内容仍在 `.rodata`。
- 没有重定向、管道、作业控制、信号和前后台。
- U-mode trap frame 仍在用户栈上，依赖 `sstatus.SUM`。
- 没有页错误处理、按进程页表、优先级继承和硬实时最坏延迟统计。
