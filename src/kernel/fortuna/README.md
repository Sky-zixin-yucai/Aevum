# Fortuna

Fortuna 是目标 RISC-V 32 位的新内核。当前是 P2.2.2 + P4.4 + P5.0 + F002.1 + F002.2：
shell 在 U-mode，`SYS_READ` 阻塞读终端，`SYS_EXEC` 能装入第二个 U-mode 程序；ramfs
仍是第一层，virtio-blk 上的 FortunaFS 作为第二层挂到 `/disk`，支持覆盖写、
创建空文件、追加/扩展和截断，中间隔一层 8 槽写穿块缓存。P5.0 增加了 8 槽
文件描述符表，`cat` 和 `write` 改走 `open/read/write/close`；F002.1 把 fd 表
搬进进程描述符，16 个静态进程槽各自持有 fd 表，U-mode shell 绑定 PID 1，
调度切换时同步当前进程；F002.2 让进程状态跟随线程 READY/RUNNING/BLOCKED/
ZOMBIE，并记录进入 BLOCKED 的累计次数。

## 已接通

- OpenSBI 引导，内核在 S-mode、`0x80200000`；Sv32 + U-mode + 系统调用。
- `trap.S` 保存 `x1..x31 / sepc / sstatus`；定时器、软件中断、PLIC 外部中断可用。
- `sched.c` 提供 32 级优先级、10 ms 定时抢占、定时阻塞和 idle。
- `user/shell.c` 链接在 `0x81000000`，运行 U-mode shell；提示符 `fortuna> `。
- `SYS_READ` 阻塞等待终端行；`SYS_WRITE` 输出；`SYS_EXIT` 退出线程。
- `SYS_EXEC` 接受 `FEXE` 头的平铺镜像，把正文拷到用户代码页 `0x81000004`，
  重新设置 trap frame 后返回 U-mode。
- `user/lib.h` 是最小用户库，只含 syscall 包装，不链接 libc。
- syscall 还提供 VFS 枚举/读取/覆盖写/创建/追加/截断、块缓存计数、tick 和
  线程槽查询。
- `fd.c` 提供 8 槽文件描述符表：`0/1/2` 预置为 stdin/stdout/stderr，
  其余槽用 `SYS_OPEN` 绑定 VFS 节点；每个 fd 保存节点、offset、读写权限。
  `SYS_FD_READ/WRITE` 推进 offset，`SYS_FD_SEEK` 只允许在文件大小内定位。
- `process.c` 提供 16 个静态进程描述符；每个进程持有 `struct fd_table` 和
  绑定线程。U-mode shell 启动时分配 PID 1、置 READY 并绑定线程；
  `sched_switch()` 切到带进程的线程时更新 current process，切到 idle 时清空。
  F002.2 在调度器的线程状态切换点同步进程状态，`blocks` 记录进入 BLOCKED 的
  累计次数；`SYS_GETPID` 返回当前 PID，`SYS_THREAD_PID` 返回线程槽绑定的 PID，
  `SYS_PROC_STATE/SYS_PROC_BLOCKS` 读进程状态和阻塞计数。
- `tty.c` 维护编辑行、4 行输入队列、回显、退格和 Ctrl-C。
- `vfs.c` + `ramfs.c`：12 个静态节点；ramfs 注册四个 `.rodata` 文件。
- `fortunafs.c`：解析 virtio-blk 上的 FortunaFS v1 镜像，把根目录条目
  以 `disk/<name>` 形式注册到 VFS；文件按 512 字节块从磁盘按需读取，
  允许在既有文件大小内按 offset 覆盖写；P4.4 增加空文件创建、追加/扩展、
  截断，以及 inode 和根目录回写。
- `block_cache.c`：8 个 512 字节槽，读缓存、写穿；`cache` 命令读命中/缺失/
  写次数，块大小固定 512 B。
- `drivers/virtio_blk.c`：扫描 `0x10001000 + i*0x1000` 的 MMIO 槽，兼容
  legacy（version 1）和 modern（version 2）；8 项 split queue，轮询 used ring，
  单次读或写 512 字节扇区，超时返回错误。

## 构建

```bash
make          # RV32 S-mode + U-mode 内核
make test     # F001/F002.1/F002.2 进程单测 + P5.0 fd 单测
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
fortunafs: mounted /disk, files 4
```

这里 `files 4` 是 `make disk` 生成的干净镜像；`touch` 创建后会增长。

`v1` 是 QEMU 默认 legacy MMIO；加 `-global virtio-mmio.force-legacy=false`
会走 modern 路径并打印 `v2`，两种都验证过 FortunaFS 挂载、读取和写穿。

shell 内建命令：

```text
help    show this list
echo    print arguments
uptime  print scheduler ticks
ps      list slots, process state and block count
pid     print current process id
ls      list ramfs and disk files
cat     print a file
write   overwrite bytes: write <path> [@offset] <text>
cache   print block cache counters
touch   create an empty disk file: touch <path>
append  append text: append <path> <text>
truncate shrink a disk file: truncate <path> <size>
exec    replace this image with a raw user program
clear   clear the terminal
```

`ls` 列出 `/motd`、`/README`、`/hello.txt`、`/exec`，带盘时还有
`/disk/hello.txt`、`/disk/long.txt`、`/disk/README`、`/disk/scratch.txt`
（128 B，供覆盖写测试）。`cat /disk/hello.txt` 会分块读完整个文件，不是只读
前 128 字节。`write /disk/scratch.txt P4.3` 从 offset 0 覆盖写；`write
/disk/long.txt @500 P4.3` 从 offset 500 开始覆盖，跨 512 B 块边界。写只允许
落在已有文件大小内，不改变 inode 的 size/blocks。

P4.4 的创建、追加和截断：

```text
fortuna> touch /disk/demo.txt
touch: created /disk/demo.txt
fortuna> append /disk/demo.txt hello
append: 5 bytes
fortuna> cat /disk/demo.txt
hello
fortuna> truncate /disk/demo.txt 3
truncate: 3 bytes
fortuna> cat /disk/demo.txt
hel
```

创建写空 inode、根目录项和 root inode size；追加缺块时扫描所有 inode 的
直接块引用找空闲块，写数据后再写 inode；截断只收缩，清掉超出新 size 的
direct 引用，不清零被释放块。重启后 `files` 从 4 变 5，`cat` 仍是 `hel`。
`cache` 打印块缓存命中、缺失和写穿次数。`ps` 列出调度器槽；`uptime` 打印
10 ms tick。`exec /exec` 会用 `/exec` 替换当前 shell，第二个程序打印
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
├─ fd.c / fd.h
├─ tty.c / tty.h
├─ vfs.c / vfs.h
├─ ramfs.c / ramfs.h
├─ fortunafs.c / fortunafs.h
├─ block_cache.c / block_cache.h
├─ mkffs.c                    # host 端镜像生成器，不链接内核
├─ process.c / process.h      # 16 个进程槽、每进程 fd、线程绑定；已链接内核
├─ test_process.c
├─ test_fd.c                  # P5.0/F002.1 fd host 单测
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
`.user.text/.user.rodata`，链接进内核的 `.user` 段。F002.2 的 shell `.user` 为
`0x1bf0`（7152 B），仍占 `0x81000000..0x81001fff` 两个代码页，用户栈在
`0x81002000..0x81002fff`；syscall 用户指针范围相应扩到
`0x81000000..0x81002fff`。`exec.c` 单独链接成 `0x81000004` 的 ELF，
`llvm-objcopy -O binary` 得到正文，前面加 4 字节 `FEXE` 头，再用 `xxd -i`
嵌进内核 `.rodata`，注册为 `/exec`。

## 当前边界

- `SYS_EXEC` 只认 `FEXE` + 平铺 RV32 镜像，不是 ELF 加载器；没有参数和环境。
- 成功 exec 会替换 shell；第二个程序退出后没有 shell 重新拉起。
- 只有 U-mode shell 一个用户进程；没有 `fork/wait`、信号和作业控制。进程状态
  已跟随线程 READY/RUNNING/BLOCKED/ZOMBIE，`blocks` 统计每次进入 BLOCKED；
  没有按进程页表。
- `SYS_READ` 通过 TTY 每 10 ms 轮询实现阻塞，不是真正的等待队列。
- VFS 是平铺路径表，不是树；`/disk` 是前缀挂载，也没有目录对象和嵌套目录。
- FortunaFS 支持创建空文件、追加/扩展和截断：16 个固定 inode、单块根目录
  （最多 16 项）、4 个直接块指针，单文件最大 2 KiB；没有间接块、块位图、
  权限和 fsck。不能删除、重命名或创建嵌套目录；块分配靠扫描所有 inode 的
  直接块引用。创建/追加的元数据写入不是事务，失败可能留下孤儿 inode、
  不可见目录项或已写但未计入 size 的数据；`truncate` 不清零被释放块。
  VFS 只有 12 个节点，创建会在写盘前检查空槽。
- 块缓存 8 槽、写穿、无预读、无回写、无淘汰脏块处理；缓存只按扇区号索引，
  单核且没有并发写者，未实现一致性协议。
- `cat` 通过 fd 每次读 128 字节，由内核 fd offset 推进；没有页缓存，也没有
  `O_CREAT/O_TRUNC`、重定向和管道。
- 文件内容在 `.rodata`（ramfs）或 virtio-blk 扇区（FortunaFS）；ramfs 仍然
  只读，覆盖写只对 `/disk` 生效。
- 块设备用轮询等待 used ring，没有中断、DMA 描述符链扩展和批量请求；
  virtio-blk 每次只发一个 512 B 读或写。
- U-mode trap frame 仍在用户栈上，靠 `sstatus.SUM`；没有独立内核 trap 栈。
- exec 会在内核态把用户代码页临时改成 RW，再改回 RX；没有 per-process 页表。
- 没有页错误处理、优先级继承和硬实时最坏延迟统计。

## 下一步

F002.2 已经把进程状态接到调度器的线程切换点：shell 阻塞读终端时进程转
BLOCKED，唤醒后经 READY 回到 RUNNING，`ps` 的 BLK 列能看到计数增长。下一步
补 `fork/wait` 和按进程页表，再做 pipe/重定向；FortunaFS 的删除、块位图和 fsck
可以独立推进。
