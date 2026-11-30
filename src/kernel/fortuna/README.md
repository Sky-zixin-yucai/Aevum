# Fortuna

Fortuna 是目标 RISC-V 32 位的新内核。当前是 P2.2.2 + P4.2：shell 在 U-mode，
`SYS_READ` 阻塞读终端，`SYS_EXEC` 能装入第二个 U-mode 程序；ramfs 仍是第一层，
virtio-blk 上的 FortunaFS 只读镜像作为第二层挂到 `/disk`。

## 已接通

- OpenSBI 引导，内核在 S-mode、`0x80200000`；Sv32 + U-mode + 系统调用。
- `trap.S` 保存 `x1..x31 / sepc / sstatus`；定时器、软件中断、PLIC 外部中断可用。
- `sched.c` 提供 32 级优先级、10 ms 定时抢占、定时阻塞和 idle。
- `user/shell.c` 链接在 `0x81000000`，运行 U-mode shell；提示符 `fortuna> `。
- `SYS_READ` 阻塞等待终端行；`SYS_WRITE` 输出；`SYS_EXIT` 退出线程。
- `SYS_EXEC` 接受 `FEXE` 头的平铺镜像，把正文拷到用户代码页 `0x81000004`，
  重新设置 trap frame 后返回 U-mode。
- `user/lib.h` 是最小用户库，只含 syscall 包装，不链接 libc。
- syscall 还提供 VFS 枚举/读取、tick 和线程槽查询。
- `tty.c` 维护编辑行、4 行输入队列、回显、退格和 Ctrl-C。
- `vfs.c` + `ramfs.c`：12 个静态节点；ramfs 注册四个 `.rodata` 文件。
- `fortunafs.c`：解析 virtio-blk 上的只读 FortunaFS v1 镜像，把根目录条目
  以 `disk/<name>` 形式注册到 VFS；文件按 512 字节块从磁盘按需读取。
- `drivers/virtio_blk.c`：扫描 `0x10001000 + i*0x1000` 的 MMIO 槽，兼容
  legacy（version 1）和 modern（version 2）；8 项 split queue，轮询 used ring，
  单次读 512 字节扇区，超时返回错误。

## 构建

```bash
make          # RV32 S-mode + U-mode 内核
make test     # F001 host 单测
make run      # OpenSBI + QEMU virt，无块设备
make disk     # mkffs 生成 1 MiB FortunaFS build/rv32/disk.img
make run-disk # QEMU + virtio-blk，挂上面的 disk.img
```

`make run` 等价于：

```bash
qemu-system-riscv32 -machine virt -m 128M -nographic -bios default \
  -kernel build/rv32/kernel.elf
```

`make run-disk` 额外加：

```bash
-drive file=build/rv32/disk.img,if=none,format=raw,id=hd0 \
-device virtio-blk-device,drive=hd0
```

预期输出开头：

```text
Fortuna S-mode boot
shell ready
Fortuna user shell (U-mode)
fortuna>
```

带盘时，在 `Fortuna S-mode boot` 后还会出现：

```text
virtio-blk: base 0x10008000 v1 sectors 2048
fortunafs: mounted /disk, files 3
```

`v1` 是 QEMU 默认 legacy MMIO；加 `-global virtio-mmio.force-legacy=false`
会走 modern 路径并打印 `v2`，两种都验证过 FortunaFS 挂载和文件读取。

shell 内建命令：

```text
help    show this list
echo    print arguments
uptime  print scheduler ticks
ps      list scheduler slots
ls      list ramfs and disk files
cat     print a file
exec    replace this image with a raw user program
clear   clear the terminal
```

`ls` 列出 `/motd`、`/README`、`/hello.txt`、`/exec`，带盘时还有
`/disk/hello.txt`、`/disk/long.txt`、`/disk/README`。`cat /disk/hello.txt`
会分块读完整个文件，不是只读前 128 字节。`ps` 列出调度器槽；`uptime`
打印 10 ms tick。`exec /exec` 会用 `/exec` 替换当前 shell，第二个程序打印
`exec: U-mode program from ramfs` 后调用 `SYS_EXIT`，之后只剩 idle。
`SYS_EXEC` 成功时不返回；路径不存在或没有 `FEXE` 头时返回 -1，shell 打印
`exec: failed: <path>`。

## 目录

```text
fortuna/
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
├─ mkffs.c                    # host 端镜像生成器，不链接内核
├─ process.c / process.h      # F001，仅 host 单测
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
   ├─ lib.h                    # syscall 包装，header-only
   ├─ shell.c                  # U-mode shell
   ├─ exec.c                   # 第二个 U-mode 程序
   ├─ user.ld                  # exec 镜像链接到 0x81000004
   └─ README.md
```

汇编用 GNU as / clang 的 `.S`，不是 NASM；工具链是
`clang --target=riscv32-unknown-elf -march=rv32imac -mabi=ilp32`。
用户 shell 先编译成对象，再由 `llvm-objcopy` 把 `.text/.rodata` 改名为
`.user.text/.user.rodata`，链接进内核的 `.user` 段。`exec.c` 单独链接成
`0x81000004` 的 ELF，`llvm-objcopy -O binary` 得到正文，前面加 4 字节
`FEXE` 头，再用 `xxd -i` 嵌进内核 `.rodata`，注册为 `/exec`。

## 当前边界

- `SYS_EXEC` 只认 `FEXE` + 平铺 RV32 镜像，不是 ELF 加载器；没有参数和环境。
- 成功 exec 会替换 shell；第二个程序退出后没有 shell 重新拉起。
- 没有 `fork`、`wait`、文件描述符、信号和作业控制。
- `SYS_READ` 通过 TTY 每 10 ms 轮询实现阻塞，不是真正的等待队列。
- VFS 是平铺路径表，不是树；`/disk` 是前缀挂载，也没有目录对象和嵌套目录。
- FortunaFS 只读：superblock + 16 个固定 inode + 单块根目录 + 4 个直接块指针，
  单文件最大 2 KiB；没有间接块、写回、块缓存、权限和 fsck。
- `cat` 每次 syscall 读 128 字节，由 shell 循环推进 offset；没有 fd、seek 或
  页缓存。
- 文件内容在 `.rodata`（ramfs）或 virtio-blk 扇区（FortunaFS）；没有持久写。
- 块设备用轮询等待 used ring，没有中断、DMA 描述符链扩展和写请求。
- U-mode trap frame 仍在用户栈上，靠 `sstatus.SUM`；没有独立内核 trap 栈。
- exec 会在内核态把用户代码页临时改成 RW，再改回 RX；没有 per-process 页表。
- 没有页错误处理、优先级继承和硬实时最坏延迟统计。

## 下一步

P4.2 已经把只读文件从 virtio-blk 挂进 VFS；下一步可以做 P4.3 写路径和块缓存，
或者先做 P5 重定向、管道和作业控制。届时才需要 `fork/wait` 和每进程页表。
