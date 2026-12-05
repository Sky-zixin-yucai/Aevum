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

## P2.1 TTY 行规程与内核 shell

状态：已完成（QEMU `virt` + OpenSBI）。

实现：

- `tty.c` / `tty.h`
- `shell.c` / `shell.h`
- `drivers/uart.c` 改为把 RX 字符交给 `tty_input()`
- `sched.c` 增加 `sched_ticks()`、`sched_thread_capacity()`、
  `sched_thread_info()`、`sched_state_name()`
- `main.c` 建立 shell 线程，H/L 演示线程退出启动路径

范围：

- TTY 编辑行 128 字节，4 行输入队列；支持回显、退格、Ctrl-C。
- UART IRQ 只收字符，不在中断里回显方括号。
- shell 是内核线程，优先级 4；提示符 `fortuna> `。
- 命令：`help`、`echo`、`uptime`、`ps`、`clear`；未知命令报 not found。
- `ps` 显示调度器槽的 ID、优先级和状态，不读 F001 进程表。
- 启动顺序：`user hello` → U-mode 线程退出 → shell 提示符。

不在 P2.1：

- U-mode shell、`SYS_READ`、`exec`、用户库。
- 重定向、管道、作业控制、信号、前后台。
- 阻塞等待队列（当前每 10 ms 轮询）。
- 文件系统和按进程页表。

验收：

```bash
cd src/kernel/fortuna
make
timeout 8s qemu-system-riscv32 -machine virt -m 128M -nographic \
  -bios default -kernel build/rv32/kernel.elf
```

输出开头：

```text
Fortuna S-mode boot
shell ready
user hello
Fortuna shell
fortuna>
```

输入 `help`、`echo hi there`、`ps`、`uptime`、`nosuch`，分别看到命令表、
`hi there`、线程槽、tick 数、`sh: nosuch: not found`。
退格后命令结果正确；Ctrl-C 丢弃当前行并回到提示符；连续两行能按队列顺序执行。

## P3.1 只读 VFS 与 ramfs

状态：已完成（QEMU `virt` + OpenSBI）。

实现：

- `vfs.c` / `vfs.h`
- `ramfs.c` / `ramfs.h`
- `shell.c` 增加 `ls` 和 `cat`
- `main.c` 启动时 `ramfs_init()`

范围：

- 8 个静态 `vfs_node`；名称去前导 `/`，最长 23 字节；平铺精确匹配。
- 注册 `/motd`（34 B）、`/README`（76 B）、`/hello.txt`（17 B）。
- `vfs_lookup()` 支持 `motd` 和 `/motd`；没有目录、inode、fd、写和权限。
- `ls` 打印路径和字节数；`cat` 按 size 输出，未知路径报错。
- VFS 是两层设计的第一层，内容在 `.rodata`，不接块设备。

不在 P3.1：

- 可写文件、目录、fd、open/read/write、权限。
- virtio-blk 和持久化格式。
- U-mode shell、`SYS_READ/exec`、重定向、管道、作业控制。

验收：

```bash
cd src/kernel/fortuna
make
timeout 7s qemu-system-riscv32 -machine virt -m 128M -nographic \
  -bios default -kernel build/rv32/kernel.elf
```

输入：

```text
ls
cat /motd
cat /nope
cat
```

分别看到三个文件及大小、motd 内容、`cat: no such file: /nope`、
`cat: missing path`。

## P2.2.1 U-mode shell、阻塞 read 与 VFS syscall

状态：已完成（QEMU `virt` + OpenSBI）。

实现：

- `user/shell.c`：C 语言 U-mode shell，链接 `0x81000000`，无 libc。
- `user/README.md` 更新为 U-mode shell 边界。
- `syscall.c/h` 增加 `SYS_READ`、VFS 枚举/读取、tick、线程槽查询。
- `sched.c` 的等待路径补 `sstatus.SIE`，内核线程初始 frame 补 SUM。
- `main.c` 只建立 U-mode shell；内核 shell 和 `user/init.S` 删除。
- Makefile 用 `llvm-objcopy` 把用户对象的 `.text/.rodata` 改名为
  `.user.text/.user.rodata`。

范围：

- shell：`help/echo/uptime/ps/ls/cat/clear`，提示符 `fortuna> `。
- `SYS_READ` 阻塞读行；队列空时每 10 ms 轮询，Ctrl-C 返回 -1。
- 用户指针限制 `0x81000000..0x81002000`。
- `SYS_VFS_*` 只做平铺只读节点，`cat` 单次读 128 字节。
- 阻塞 syscall 期间可切到 idle；定时器/UART 到达后用户线程恢复。

不在 P2.2.1：

- `SYS_EXEC`、`fork`、ELF 加载、第二个用户程序、用户库。
- 独立内核 trap 栈；trap frame 仍在用户栈，靠 SUM。
- 重定向、管道、信号、作业控制。
- 可写 VFS、virtio-blk 持久文件系统。

验收：

```bash
cd src/kernel/fortuna
make
timeout 7s qemu-system-riscv32 -machine virt -m 128M -nographic \
  -bios default -kernel build/rv32/kernel.elf
```

输出开头：

```text
Fortuna S-mode boot
shell ready
Fortuna user shell (U-mode)
fortuna>
```

输入 `help`、`echo hi`、`ls`、`cat /motd`、`ps`、`uptime`、`nosuch`，
分别看到命令表、`hi`、三个文件、motd 内容、线程槽、tick 数、not found。
退格后命令结果正确；Ctrl-C 丢弃当前行并回到提示符；连续两行按队列顺序执行。

## P2.2.2 最小用户库与 SYS_EXEC

状态：已完成（QEMU `virt` + OpenSBI）。

实现：

- `user/lib.h`：header-only syscall 包装，shell 和 exec 程序共用。
- `user/exec.c`：第二个 U-mode 程序，链接 `0x81000004`，打印后 `SYS_EXIT`。
- `user/user.ld`：exec 镜像链接脚本，`.user_entry` 固定在页内偏移 4。
- `SYS_EXEC`（号 11）：校验 `FEXE` 头，复制正文到用户代码页，重设 trap frame。
- `vm.c/h` 增加 `vm_user_code_writable/executable`，临时改 PTE 权限，
  复制后恢复 U|RX 并执行 `fence.i`。
- Makefile 链接 exec ELF、`llvm-objcopy -O binary`、加 `FEXE` 头、`xxd -i`
  嵌入内核，`ramfs` 注册 `/exec`。
- shell 增加 `exec <path>`；`ls` 显示 `/exec`。
- 文档同步到 P2.2.2。

范围：

- `/exec` 是 4 字节 `FEXE` + 67 字节正文，共 71 字节。
- `SYS_EXEC` 成功不返回；路径不存在、缺 `FEXE`、或文件超过 4 KiB 返回 -1。
- 代码页复制期间 U|RW，执行前改回 U|RX；`sfence.vma` + `fence.i`。
- 新 trap frame 清零通用寄存器，`sepc=0x81000004`，`sstatus=SPIE|SUM`。
- 第二个程序退出后只剩 idle，不会回到 shell。

不在 P2.2.2：

- ELF 加载器、argv/envp、`fork/wait`、文件描述符。
- 每进程页表、独立内核 trap 栈、页错误处理。
- 重定向、管道、信号、作业控制。
- 可写 VFS、virtio-blk 持久文件系统。

验收：

```bash
cd src/kernel/fortuna
make
timeout 7s qemu-system-riscv32 -machine virt -m 128M -nographic \
  -bios default -kernel build/rv32/kernel.elf
```

输入：

```text
ls
exec /nope
exec /motd
exec /exec
```

输出依次包含 `/exec  71 bytes`、`exec: failed: /nope`、
`exec: failed: /motd`、`exec: U-mode program from ramfs`。
`exec /motd` 因没有 `FEXE` 头被拒绝；`exec /exec` 后不再出现提示符。

## P4.1 virtio-blk 块设备扇区读

状态：已完成（QEMU RV32 `virt`，legacy 和 modern MMIO 都验收）。

> 历史记录：P4.2 起 `make disk` 改为生成 FortunaFS 镜像，下面“文本扇区 0”
> 的命令和输出只对应 P4.1 当时的测试盘，不再适用于当前代码。

实现：

- `drivers/virtio_blk.h`：`virtio_blk_init()`、`virtio_blk_read(sector, buf)`、
  `virtio_blk_capacity()`、`virtio_blk_base()`、`virtio_blk_version()`。
- `drivers/virtio_blk.c`：扫描 8 个 MMIO 槽，支持 version 1（legacy）和
  version 2（modern）；8 项 split queue，4 KiB 对齐。
- legacy：`GuestPageSize 0x028`、`QueueNum 0x038`、`QueueAlign 0x03c`、
  `QueuePFN 0x040`，used ring 放 `queue_mem + 4096`。
- modern：`QueueReady 0x044`、desc `0x080/0x084`、avail `0x090/0x094`、
  used `0x0a0/0x0a4`，协商 `VIRTIO_F_VERSION_1`。
- 请求链：16 字节头 + 512 字节扇区 + 1 字节状态；`fence` 后
  `QueueNotify`，轮询 used ring，超时 2,000,000 个 `rdtime`。
- `main.c` 在 `vm_enable()` 前调用 `probe_block_device()`，打印设备基址、
  版本、扇区数和扇区 0 前 32 字节；无设备时静默。
- `Makefile` 新增 `disk` 生成 1 MiB `build/rv32/disk.img`（偏移 0 写
  `FORTUNA-P4 sector 0\n`），`run-disk` 用 `virtio-blk-device` 挂盘。

范围：

- 只做 512 字节扇区读，不做写、块缓存、分区扫描和文件系统。
- `virtio_blk_read()` 失败返回 `-1`（无设备/空指针）、`-2`（used ring 超时）、
  `-3`（used id 非 0 或状态非 0）。
- 用轮询完成，不注册 virtio 中断；`InterruptACK` 只清状态位。
- `ramfs` 和 `/exec` 仍在 `.rodata`，没有挂到块设备。

不在 P4.1：

- P4.2 的 superblock、inode、目录、块映射和持久挂载。
- 写路径、多扇区请求、散列描述符链和 DMA 缓存维护。
- virtio PCI、实体板卡和多队列。

验收：

```bash
cd src/kernel/fortuna
make clean
make
make disk
make run-disk
```

带盘输出包含：

```text
virtio-blk: base 0x10008000 v1 sectors 2048
virtio-blk: sector 0: FORTUNA-P4 sector 0
```

modern 路径：

```bash
timeout 5s qemu-system-riscv32 -machine virt -m 128M -nographic \
  -bios default -kernel build/rv32/kernel.elf \
  -drive file=build/rv32/disk.img,if=none,format=raw,id=hd0 \
  -device virtio-blk-device,drive=hd0 \
  -global virtio-mmio.force-legacy=false
```

输出 `v2`，同样读到 `FORTUNA-P4 sector 0`。无盘 `make run` 不打印
`virtio-blk`，shell 和 `ls` 仍正常；`make test` 仍输出
`fortuna process tests: OK`。

## P4.2 只读 FortunaFS 与 VFS 磁盘挂载

状态：已完成（QEMU RV32 `virt`，legacy 和 modern MMIO 都验收）。

实现：

- `fortunafs.h` / `fortunafs.c`：只读 FFS1 解析器，读 superblock、inode 表、
  根目录和文件数据块，把根目录条目注册到 VFS。
- `mkffs.c`：host 端镜像生成器，输出 1 MiB `build/rv32/disk.img`，不链接内核。
- `vfs.h` / `vfs.c`：节点扩到 12 个；新增 `vfs_register_file()` 和
  `vfs_read_node()`，ramfs 节点走 `.rodata`，磁盘节点走 inode 读取回调。
- `syscall.c`：`SYS_VFS_READ` 改为 `a0=槽/a1=offset/a2=缓冲/a3=容量`；
  `SYS_EXEC` 改为通过 `vfs_read_node()` 读文件，不再直接解引用 `node->data`。
- `user/lib.h`：新增 `syscall4`；`user/shell.c` 的 `cat` 循环读 128 字节块，
  可以完整打印多块文件。
- `main.c`：`mount_block_device()` 初始化 virtio-blk 后调用
  `fortunafs_mount("disk")`，打印基址、版本、容量和挂载文件数。
- `Makefile`：新增 `FORTUNAFS_OBJ` 和 host `mkffs`；`make disk` 生成 FFS 镜像，
  `make run-disk` 挂载。

磁盘格式：

- sector 0：superblock，magic `FFS1`、version 1、block size 512、total blocks、
  inode start/count、root inode、data start。
- sector 1：16 个 32 字节 inode；mode、size、块数、4 个直接块指针。
- sector 2：根目录块；每项 32 字节，inode + 名字长度 + 24 字节名字。
- sector 3 起：文件数据。
- 单文件最多 4×512 = 2 KiB；没有间接块、双间接块和块位图。

当前镜像：

- `hello.txt` 991 B，2 个数据块。
- `long.txt` 1520 B，3 个数据块。
- `README` 480 B，1 个数据块。

范围：

- 只读挂载，路径前缀 `/disk`；VFS 仍是平铺名字表，没有目录对象和嵌套目录。
- `fortunafs` 只读，不写回、不分配块、不做权限和 fsck。
- `SYS_VFS_READ` 支持 offset，但仍按 128 字节用户缓冲循环；没有 fd 和 seek。
- 无盘或 magic 不对时 ramfs 仍可用；无效镜像打印 `fortunafs: no valid image`。
- `virtio_blk_read()` 仍是单扇区、轮询完成；FortunaFS 每次按块读，没有缓存。

不在 P4.2：

- 写请求、块分配、间接块、块缓存、目录创建和多级目录。
- 分区表、挂载表、umount 和权限。
- fd 层、open/read/write 的 POSIX 语义。
- 重定向、管道、信号、作业控制。

验收：

```bash
cd src/kernel/fortuna
make clean
make
make disk
make run-disk
```

带盘输出包含：

```text
virtio-blk: base 0x10008000 v1 sectors 2048
fortunafs: mounted /disk, files 3
```

输入：

```text
ls
cat /disk/hello.txt
cat /disk/long.txt
```

`ls` 多出 `/disk/hello.txt  991 bytes`、`/disk/long.txt  1520 bytes`、
`/disk/README  480 bytes`；`cat` 完整输出 991 B 和 1520 B 文件，证明按 offset
跨多个 512 字节块读取。modern 加
`-global virtio-mmio.force-legacy=false` 打印 `v2`，同样挂载并读出文件。
无盘 `make run` 不打印 `virtio-blk/fortunafs`，ramfs 的 `ls` 仍正常；
`make test` 输出 `fortuna process tests: OK`。

## P4.3 块设备写、写穿缓存与覆盖写

状态：已完成（QEMU RV32 `virt`，legacy 和 modern MMIO 都验收）。

实现：

- `drivers/virtio_blk.c`：把读写合并到 `blk_request()`；读用 `T_IN` 且数据
  描述符带 `VIRTIO_DESC_F_WRITE`，写用 `T_OUT` 且数据描述符不带写标志。
  新增 `virtio_blk_write(sector, buf)`，仍单扇区同步轮询。
- `block_cache.c/h`：8 槽、512 B、读缓存、写穿；缺失/写后填槽，失败失效槽；
  计数命中/缺失/写穿。
- `vfs.h/vfs.c`：`vfs_node` 增加 `write` 回调；`vfs_register_file()` 增加
  write 参数；新增 `vfs_write_node()`，只允许已有 size 内覆盖。
- `fortunafs.c`：新增 `write_file()`；按 `offset/512` 读整块、改字节、写穿，
  跨块循环；不写 inode/目录/superblock。
- `syscall.c/h`：新增 `SYS_VFS_WRITE=12`（`a0=槽/a1=offset/a2=缓冲/a3=长度`）
  和 `SYS_BLOCK_STAT=13`（0 命中/1 缺失/2 写穿）。
- `user/lib.h`：新增 `user_vfs_write()`、`user_block_stat()` 和常量。
- `user/shell.c`：新增 `write <path> [@offset] <text>` 和 `cache`；带 `@offset`
  可测试跨块写；`help` 同步。
- `mkffs.c`：根目录增加 `scratch.txt`（128 B，1 块），镜像从 3 个文件变 4 个。
- `vm.c`、`arch/riscv/linker.ld`、`syscall.c`：shell 代码超过 4 KiB，用户代码
  扩为两页 `0x81000000..0x81001fff`，用户栈移到 `0x81002000..0x81002fff`，
  用户指针范围扩到 `0x81000000..0x81002fff`。
- `Makefile`：新增 `BLOCK_CACHE_OBJ`，链接进内核。

范围：

- 写只覆盖已有文件大小内的字节，不创建、不扩展、不截断、不删除。
- 先写设备再更新缓存；写穿成功后才算完成，失败返回 -2 并失效对应缓存槽。
- 单扇区同步请求；没有批量、DMA 缓存维护、分区和中断完成。
- 缓存 8 槽、round-robin，单核无并发；没有 dirty 回写、预读和一致性协议。
- shell `write` 是单次覆盖，不是 POSIX 重定向；`cache` 是内部计数查询。

不在 P4.3：

- 块分配、inode/目录回写、创建/扩展/截断、fsck。
- fd、POSIX open/read/write、重定向、管道、信号、作业控制。
- 多进程页表、页错误处理、独立内核 trap 栈。

验收：

```bash
cd src/kernel/fortuna
make clean
make
make test
make disk
make run-disk
```

带盘输出包含：

```text
virtio-blk: base 0x10008000 v1 sectors 2048
fortunafs: mounted /disk, files 4
```

输入：

```text
ls
cat /disk/scratch.txt
write /disk/scratch.txt P4.3 persistent write
cat /disk/scratch.txt
cache
write /disk/long.txt @500 P4.3 cross-block write boundary test
cat /disk/long.txt
cache
```

观察：

- `ls` 多出 `/disk/scratch.txt  128 bytes`。
- 第一次 `cat` 是 `scratch: initial`；覆盖后变成 `P4.3 persistent write`，
  `cache` 出现 `writes 1`。
- `write /disk/long.txt @500 ...` 跨 512 B 块边界，`cache` 显示累计 `writes 3`
  （scratch 1 次加 long 两个块各 1 次）。
- 退出 QEMU 后不重新 `make disk`，再启动并 `cat /disk/scratch.txt`，内容仍是
  上次写入，证明写穿持久。
- modern 加 `-global virtio-mmio.force-legacy=false` 打印 `v2`，同样可写可读。
- 无盘 `make run` 不打印 `virtio-blk/fortunafs`，`cache` 为 0，ramfs 正常；
  `write /motd hi` 返回失败，说明 ramfs 无写回调。

`make test` 仍输出 `fortuna process tests: OK`，但只覆盖 host process，
不覆盖 FortunaFS 写路径。

历史说明：P4.2 记录里的 `files 3` 和三个文件是 P4.2 当时的镜像；P4.3 起
`mkffs` 增加 `scratch.txt`，当前输出是 `files 4`。

## P4.4 创建、追加、截断与 inode/目录回写

状态：已完成（QEMU RV32 `virt`，legacy 和 modern MMIO、无盘回归都验过）。

实现：

- `fortunafs.c`：新增 `put16/put32`、`save_inode()`；创建时写空 inode、
  根目录项和 root inode size；`find_free_inode()` 从 inode 1 起跳过 root；
  `block_in_use()`/`alloc_blocks()` 扫描所有 inode 的 4 个直接块引用，分配
  最低空闲块，没有持久块位图。
- `fortunafs.c`：`write_file()` 支持覆盖和 `offset == inode.size` 的追加/扩展；
  缺块先分配并清零，末尾块写后清零块尾，数据成功后再 `save_inode()`。
  `truncate_file()` 只允许收缩，更新 size/blocks 并清掉超出范围的 direct 引用，
  不清零被释放块。
- `fortunafs.c`：`parse_disk_name()`、`dir_has_name()`、`create_file()` 和导出
  `fortunafs_create()`；只接受 `disk/<name>` 或 `/disk/<name>`，拒绝嵌套 `/`；
  创建前检查重名、根目录容量和 VFS 空槽，避免 VFS 满时先写盘再注册失败。
- `vfs.h/vfs.c`：`vfs_node` 增加 `truncate`；`vfs_register_file()` 变为
  `(name,size,inode,read,write,truncate)`；新增 `vfs_append_node()`、
  `vfs_truncate_node()`、`vfs_set_size()`、`vfs_has_free_slot()`。
- `syscall.c/h`：新增 `SYS_VFS_CREATE=14`（`a0=路径`）、
  `SYS_VFS_APPEND=15`（`a0=槽/a1=缓冲/a2=长度`）、
  `SYS_VFS_TRUNCATE=16`（`a0=槽/a1=新大小`）；`copy_user_string()` 校验路径。
- `user/lib.h`：新增 `user_vfs_create/user_vfs_append/user_vfs_truncate`。
- `user/shell.c`：新增 `touch/append/truncate`，同步 `help`；`parse_u32`
  支持字符串结束，`truncate` 拒绝数字后的多余参数；`touch` 失败提示覆盖重名、
  容量和无盘。

范围：

- 创建只做空文件，不写初始内容；单文件最大 2048 B，根目录最多 16 项，
  VFS 最多 12 个节点。
- 追加只在 EOF 扩展；覆盖仍只允许已有 size 内的字节，旧 `SYS_VFS_WRITE`
  不扩展。
- 截断只收缩；释放块只清 direct 引用，不清零数据，也不删除目录项。
- 没有删除、重命名、嵌套目录、间接块、块位图、权限、fsck 和事务回滚。
- 创建顺序 inode → 目录项 → root inode size；追加先写数据块后写 inode；
  任一步失败可能留下孤儿 inode、不可见目录项或未计入 size 的数据。
- 单核，没有并发写者协议；块分配是 O(inode 数 × 4) 扫描。

不在 P4.4：

- 删除/重命名、嵌套目录、块位图、fsck、事务。
- fd、POSIX open/read/write、重定向、管道、信号、作业控制。
- 多进程页表、页错误处理、独立内核 trap 栈。

验收：

```bash
cd src/kernel/fortuna
make clean
make
make test
make disk
```

`make clean && make` 无 `-Werror` 警告；`make test` 输出
`fortuna process tests: OK`（只覆盖 host process）；`.user` 为 `0x1990`
（6544 B），linker 断言仍在两页 8 KiB 内。

legacy 带盘启动后 `fortunafs: mounted /disk, files 4`。创建/追加/截断：

```text
touch /disk/demo.txt
append /disk/demo.txt hello
cat /disk/demo.txt
cache
truncate /disk/demo.txt 3
cat /disk/demo.txt
cache
ls
```

观察：

- `touch: created /disk/demo.txt`；`append: 5 bytes`；`cat` 为 `hello`；
  `cache hits 64 misses 3 writes 5`。
- `truncate: 3 bytes`；`cat` 为 `hel`；`cache hits 68 misses 3 writes 6`；
  `ls` 显示 `/disk/demo.txt  3 bytes`。
- 不重做镜像，重启后 `fortunafs: mounted /disk, files 5`，
  `cat /disk/demo.txt` 仍为 `hel`，`cache hits 6 misses 4 writes 0`，说明
  目录项、inode size/blocks/direct 都已写穿持久。

跨块追加和截断矩阵：

- 新建 `new.txt`，连续 6 次 `append` 90 B，共 540 B；`cat` 输出 540 个 A，
  跨 512 B 块边界。
- `truncate 3` 后 `cat` 为 `AAA`；再 `append XYZ` 后为 `AAAXYZ`；
  `truncate 0` 后 `cat` 为空；`truncate 2000` 返回
  `truncate: failed (larger than file or read-only)`，文件仍为 0。
- 另一轮 `trace.txt` 6 次追加 90 B 后 `cache hits 131 misses 3 writes 16`；
  `truncate 3` 后 `cache hits 135 misses 3 writes 17`，重启后 `files 5`、
  `cat` 为 `AAA`。

上限和容量：

- `long.txt` 1520 B，连续 `append` 90 B 五次到 1970 B；第六次返回
  `append: failed (read-only or size limit)`，`ls` 仍为 1970 B，说明 2048 B
  上限在写 inode 前被拒绝。
- 在 VFS 已有 10 个节点时连续 `touch /disk/cap1.txt`、`cap2.txt`，第 11/12
  个槽成功；第三个 `touch /disk/cap3.txt` 返回
  `touch: failed (existing, full, or read-only)`，`ls` 没有 `cap3.txt`。
  重启后 `fortunafs: mounted /disk, files 8`，仍没有 `cap3.txt`，说明 VFS
  空槽检查发生在写盘前，没有留下孤儿 inode/目录项。
- `touch /disk/abcdefghijklmnopqr`（name 18，带前导斜杠的路径 24 字符）
  成功，`ls` 显示 0 B；再加一个字符的 19 字符名字失败，验证
  `SYS_VFS_CREATE` 的路径缓冲为 `VFS_NAME_MAX + 1` 且 VFS 平铺名字上限生效。

modern 和回归：

- modern 加 `-global virtio-mmio.force-legacy=false` 打印 `v2`；
  `touch /disk/m.txt` → `append modern` 6 B → `cat` 为 `modern` →
  `truncate 3` → `cat` 为 `mod`，`cache hits 77 misses 3 writes 6`。
- 无盘 `make run` 不打印 `virtio-blk/fortunafs`；`touch /disk/a.txt`、
  `append /motd hi`、`truncate /README 10` 都返回失败，`cache` 为
  `hits 0 misses 0 writes 0`。
- `exec /exec` 仍输出 `exec: U-mode program from ramfs`，ramfs exec 回归通过。

历史说明：P4.3 记录里的 `files 4` 和四个文件仍是 `mkffs` 初始镜像；P4.4
创建后计数会增长，运行测试时不要假定固定为 4。

## F001 进程描述符、存放、状态、当前进程状态

状态：F001 接口保留；F002.1 已把 `process.c` 链接进内核，并给进程加 fd 表和线程绑定。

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

## P5.0 文件描述符 ABI

状态：已完成（QEMU RV32 `virt`，legacy、modern 和无盘回归都验过）。
F002.1 已把这里的 `fd_init()` 和全局表替换为每进程 `fd_table`。

实现：

- `fd.h/fd.c`：8 槽静态 fd 表；`0/1/2` 由 `fd_init()` 预置为 TTY
  stdin/stdout/stderr；`fd_open()` 查 VFS 节点并分配最小空槽，
  `fd_read/fd_write` 用并推进 fd offset，`fd_seek` 只允许文件大小内，
  `fd_close` 释放槽。
- `syscall.h/syscall.c`：新增 `SYS_OPEN=17`（`a0=路径/a1=flags`）、
  `SYS_CLOSE=18`（`a0=fd`）、`SYS_FD_READ=19`（`a0=fd/a1=缓冲/a2=长度`）、
  `SYS_FD_WRITE=20`、`SYS_FD_SEEK=21`（`a0=fd/a1=offset`）；路径缓冲仍为
  `VFS_NAME_MAX + 1`，用户缓冲检查复用 `user_range_ok()`。
- `user/lib.h`：新增 `user_open/user_close/user_fd_read/user_fd_write/
  user_fd_seek` 和 `FD_RDONLY/FD_WRONLY/FD_RDWR`。
- `user/shell.c`：`cat` 改为 `open → read 循环 → close`；`write` 改为
  `open → seek → write → close`，删除按 VFS 槽取 size 的预检查，越界交给
  fd 写路径判断。
- `main.c`：`tty_init()` 后调用 `fd_init()`。
- `test_fd.c`：host 单测覆盖 TTY 默认 fd、只读/只写权限、offset 推进、
  越界 seek、表满、关闭后读和重复关闭。

范围：

- fd 表是内核静态全局表，只服务当前唯一用户上下文；F002 进程描述符落地后
  再搬进 `process_struct`，当前没有每进程文件表。
- flags 只有 RDONLY/WRONLY/RDWR，没有 `O_CREAT/O_TRUNC/O_APPEND`、权限位和
  引用计数；`fd_seek` 不能越过文件大小，不能负偏移。
- `SYS_VFS_OPEN/READ/WRITE` 保留，`append/truncate/ls` 还在用；`cat/write`
  已走新 fd ABI。
- 不做 pipe、重定向、`fork/wait`、FortunaFS 删除/重命名/块位图/fsck。

验收：

```bash
cd src/kernel/fortuna
make
make test
```

`make test` 输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

`.user` 为 `0x194d`（6477 B），8 KiB 链接断言通过。`make disk` 后用 legacy
QEMU 喂入 `cat /disk/long.txt`、`cat /disk/hello.txt`、`write
/disk/scratch.txt @64 AB`、`cat /disk/scratch.txt`、`write
/disk/scratch.txt @128 Z`、`write /README x`、`cat /missing`、`touch/append/
cat`、`exec /exec`：长文件完整输出，scratch 在 offset 64 出现 `AB`，越界写、
只读 ramfs 写、缺失文件都返回错误，`exec` 回归通过。modern MMIO 同样通过；
无盘下 `cat /README`、`cat /missing`、`ps` 正常。完整记录见
`docs/fortuna/usage.md` 的 P5.0 段。

## F002.1 每进程 fd 与进程/线程绑定

状态：代码、host 单测、QEMU RV32 `virt` 的 legacy 带盘、modern 带盘和无盘
回归均完成；文档已同步。

实现：

- `fd.h/fd.c` 从全局表改成显式 `struct fd_table`：`struct fd_entry` 保存
  `node/offset/used/type/readable/writable`，`fd_table_init()` 清空 8 槽并预置
  `0=TTY stdin`、`1=TTY stdout`、`2=TTY stderr`。`fd_open/fd_close/fd_read/
  fd_write/fd_seek` 都接收表指针。
- `process.h/.c`：`struct process` 增加 `u32 pid`、`struct fd_table fds` 和
  `struct thread *thread`；`process_alloc()` 初始化独立 fd 表，
  `process_bind_thread(p, t)` 绑定/解绑线程，`process_release()` 拒绝释放仍
  绑定线程的进程。
- `sched.h/.c`：`struct thread` 增加 `struct process *process`；
  `thread_create_user(entry, user_sp, priority, process)` 改为 4 参数并强制
  非空进程；`sched_switch()` 同步 `process_set_current()`，切到 idle 清空；
  新增 `sched_thread_pid(i)`。
- `main.c`：启动顺序改为 `process_system_init()` → `sched_init()` → `tty_init()`；
  shell 先分配进程、置 `PROCESS_READY`，再创建绑定该进程的 U-mode 线程，
  得到 PID 1；删除 `fd_init()`。
- `syscall.h/.c`：新增 `SYS_GETPID=22`、`SYS_THREAD_PID=23`；fd syscall 从
  `process_current()->fds` 取表，没有当前进程返回 -1。
- `user/lib.h`、`user/shell.c`：新增 `user_getpid/user_thread_pid`；`ps` 改为
  `PID TID PRI STATE`，新增 `pid` 命令。
- `Makefile`：链接 `process.o`，补 `process.h` 依赖；Windows host 目标使用
  `.exe` 后缀，避免 MSYS2 产物无后缀执行失败。
- `test_fd.c`：改为显式 fd 表，新增双表隔离测试（同节点、同 fd 槽，offset
  和关闭互不影响）。`test_process.c`：断言新进程 fd 0/1/2 已占用、fd 3 空闲，
  覆盖 READY 前绑定失败、重复绑定失败、绑定中释放失败、解绑后可释放。

范围：

- 没有 `fork`，运行时只有 PID 1 一个用户进程；双表隔离只有 host 单测证据。
- 进程状态没有完全镜像线程的 BLOCKED/ZOMBIE；shell 阻塞到 idle 时进程状态
  可能仍是 RUNNING，当前保证的是 `current_process()` 和 fd 表正确。
- 没有 pipe、重定向、`dup2`、按进程页表、`wait`、信号和进程家族树。
- `exec` 保留当前进程和 fd 表，没有换进程。

验收：

```bash
cd src/kernel/fortuna
make
make test
```

`make test` 输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

`.user` 为 `0x1ae0`（6880 B），8 KiB 链接断言通过。`kernel.elf` 41,392 B，
`llvm-size` text 26,090 / data 80 / bss 66,560 / dec 92,730。`make disk` 生成
干净 1 MiB 镜像，`files 4`。legacy 带盘 QEMU 中 `ps` 显示 idle `0 0 0 READY`
和 shell `1 1 7 RUNNING`，`pid` 输出 `pid 1`；`cat /README`、`cat
/disk/hello.txt`、`cat /disk/long.txt`、`write /disk/scratch.txt @64 AB` 和
越界/只读/缺失文件错误都通过，`exec /exec` 正常。modern 带盘同样通过；无盘
下不打印 virtio/fortunafs，`ps`、`pid`、`cat /README`、`cat /missing`、`exec`
正常。

## F002.2 进程状态跟随线程

状态：已完成；Windows host 测试、WSL 构建、QEMU RV32 `virt` 无盘/legacy 带盘/
modern 带盘回归通过。

实现：

- `process.h/.c`：`struct process` 增加 `u32 blocks`；`process_set_state()` 在
  进入 `PROCESS_BLOCKED` 时递增，释放时清零。
- `sched.c`：新增 `set_thread_state()`，所有线程状态写入集中到这里；
  READY/RUNNING/BLOCKED/ZOMBIE 同步映射到进程状态，`sched_switch()`、
  `thread_yield()`、`thread_sleep()`、`sched_tick()`、`thread_exit()`、
  `sched_exit_current()` 都改走它。
- `sched.h/.c`：新增 `sched_thread_proc_state(i)` 和
  `sched_thread_proc_blocks(i)`；无进程返回 `PROCESS_UNUSED`/0。
- `syscall.h/.c`：新增 `SYS_PROC_STATE=24`、`SYS_PROC_BLOCKS=25`，参数是线程槽。
- `user/lib.h`：新增 `user_proc_state/user_proc_blocks`。
- `user/shell.c`：`ps` 改为 `PID TID PRI TSTATE PSTATE BLK`，打印进程状态和
  阻塞计数；`help` 同步描述。
- `test_process.c`：覆盖 READY 不能直接 BLOCKED、RUNNING→BLOCKED 时 blocks
  递增、READY/RUNNING 往返不重复递增、释放后清零。

范围：

- 只有 PID 1 一个用户进程，进程状态只从绑定线程推导；没有独立的进程阻塞源、
  父子关系或 `wait`。
- BLK 是进入 BLOCKED 的累计次数。TTY 空队列每 10 ms 轮询 sleep，所以一次
  输入等待也会产生很多次计数，不是“逻辑等待次数”。
- 没有 `fork`、pipe、重定向、`dup2`、按进程页表、信号和进程家族树。
- `ps` 的 TSTATE 仍是线程状态；PSTATE 来自进程描述符。

验收：

```bash
cd src/kernel/fortuna
make
make test
```

`make test` 输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

`.user` 为 `0x1bf0`（7152 B），8 KiB 链接断言通过。`kernel.elf` 41,960 B，
`llvm-size` text 26,796 / data 80 / bss 66,624 / dec 93,500。无盘 QEMU 中
首次 `ps` 为 idle `0 0 0 READY UNUSED 0`、shell `1 1 7 RUNNING RUNNING 42`；
执行 `uptime` 后再 `ps`，shell 的 BLK 增至 141，证明进程在两次命令之间进入过
BLOCKED 并回到 RUNNING。legacy 带盘 `ps` 为 `... RUNNING RUNNING 47`，
`cat`/`write` 错误边界和 `exec` 回归通过；modern 带盘同样通过。

## F003.1 每进程 Sv32 页表与 fork/wait

状态：已完成；Windows host 测试、WSL 构建、QEMU RV32 `virt` 无盘/legacy 带盘/
modern 带盘回归通过。

实现：

- `vm.h/.c` 从单一根表扩展为 16 份 `struct vm_space`，按进程槽静态分配根表、
  二级表、两页代码和一页栈；内核根表只映射 PLIC/UART、`0x80000000` 4 MiB
  内核大页和 `0x81000000` 引导镜像大页。
- 进程二级表 3 项：两页代码 U|RX，栈页 U|RW；`vm_space_create_image()` 建镜像，
  `vm_space_clone()` 深拷贝三页，`vm_space_free()` 清槽，`vm_space_activate()`
  切 `satp`，`vm_space_code_writable/executable()` 改当前进程第一页代码权限。
- `process.h/.c` 的 `struct process` 增加 `exit_code/parent/vm/waiting_child`；
  `process_set_parent()`、`process_set_exit_code()` 和 ZOMBIE 解绑支持 fork/reap。
- `sched.h/.c` 线程槽从 4 增到 8，`stacks[8][4096]` 作为每线程内核栈；
  `thread_create_user()`/`thread_fork_user()` 把 trap frame 放到内核栈顶，
  `thread_fork_user()` 复制父 frame、`a0=0`。新增 `sched_release_thread()` 和
  `sched_wake_process()`。
- `arch/riscv/trap.S` 重写：U-mode 陷入用 `sscratch` 切内核栈，S-mode 嵌套
  保持当前 sp；进入前暂存 t0/t1，frame 16 字节对齐；退出时从 `regs[1]` 恢复
  实际 sp，U-mode 返回前把 `pad[1]` 写回 `sscratch`。
- `syscall.h/.c` 增加 `SYS_FORK=26`、`SYS_WAIT=27`；`SYS_EXIT` 保存退出码并
  唤醒等待父进程；`child_find/child_reap` 负责按 PID 查找和回收；`SYS_EXEC`
  改用当前进程的 vm，并把 `x2` 保留为 `0x81003000`。
- `fd.h` 新增 `fd_table_clone()`；fork 按字段复制 8 槽 fd 表，避免编译器生成
  `memcpy` 后链接失败。
- `user/lib.h` 增加 `user_fork/user_wait`；`user/shell.c` 增加 `fork` 命令，
  父子各写一个栈上 guard，父进程复查输出 `stack isolated`。
- `test_process.c` 增加父子关系、退出码、ZOMBIE 解绑和释放后父指针失效断言。

范围：

- `fork` 是深拷贝，不是 COW；用户地址空间固定两页代码加一页栈；线程槽 8 个，
  进程/地址空间 16 个；没有堆、按需分页和页错误处理。
- `wait` 只等待子进程，支持 `pid=0` 或指定 PID；没有 timeout、信号打断和
  非阻塞模式。父进程先退出时没有 reparent 或自动回收。
- 常驻用户进程仍只有 shell；fork 子进程打印 PID 后立即退出并被回收。
- 没有 pipe、重定向、`dup2`、信号和进程家族树；fork 只复制 fd 表，不共享
  打开文件描述。

验收：

```bash
cd src/kernel/fortuna
make
make test
```

`make test` 输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

`.user` 为 `0x1f78`（8056 B），8 KiB 链接断言通过。`kernel.elf` 47,352 B，
`llvm-size` text 30,542 / data 80 / bss 411,136 / dec 441,758。

无盘 QEMU 输入 `ps/pid/fork/ps/fork/ps/cat /README/exec /exec`：

```text
fortuna> fork
parent: forked 2
child: pid 2
parent: wait pid 2 code 7 stack isolated
fortuna> ps
PID TID PRI TSTATE PSTATE BLK
0 0 0 READY UNUSED 0
1 1 7 RUNNING RUNNING 195
...
fortuna> fork
parent: forked 3
child: pid 3
parent: wait pid 3 code 7 stack isolated
fortuna> exec /exec
exec: U-mode program from ramfs
```

两次 fork 的子 PID 从 2 增到 3；回收后 `ps` 只剩 idle 和 shell，说明线程槽、
vm space 和 PCB 已释放；`stack isolated` 说明父子栈页分离；`exec` 在新内核栈
路径下仍输出预期文本。legacy 和 modern 带盘 QEMU 均挂载 `files 4`，fork/wait、
`cat /disk/hello.txt`、`cat /README`、`cat /missing` 和 `exec /exec` 通过。
BLK 仍包含 TTY 10 ms 轮询和 wait 睡眠，不是逻辑等待次数。

## F003.2 匿名 pipe、dup2 与 shell 管道/重定向

状态：已完成；Windows host 测试、WSL 构建、QEMU RV32 `virt` 无盘/legacy 带盘/
modern 带盘回归通过。

实现：

- `vm.h/.c` 用户代码从两页扩到三页：`VM_USER_CODE_SIZE=0x3000`、三页 U|RX，
  栈移到 `VM_USER_STACK_BASE=0x81003000..0x81004000`；二级表 4 项，进程槽
  `space_code[16][0x3000]`。`linker.ld` 断言 `.user_end <= 0x81003000`。
- 新增 `pipe.h/.c`：4 个静态 pipe，每个 64 B 环形缓冲；读/写端引用计数，
  两端归零清对象。`pipe_read` 空且有写端返回 `PIPE_WOULD_BLOCK (-2)`，写端
  全关返回 0；`pipe_write` 读端全关返回 -1、满返回 -2。
- `fd.h/.c` 的 `struct fd_entry` 增加 `pipe/side`，类型增加 `FD_TYPE_PIPE`；
  新增 `fd_pipe/fd_dup/fd_dup2/fd_table_close_all`；`fd_table_clone` 为子进程
  复制 pipe 端点并递增引用；`fd_seek` 拒绝 pipe。
- `process.c` 的 `process_clear()` 先 `fd_table_close_all`，避免 fork 失败等
  路径泄漏 pipe。
- `syscall.h/.c` 增加 `SYS_PIPE=28`、`SYS_DUP=29`、`SYS_DUP2=30`、
  `SYS_PIPE_COUNT=31`；`sys_exit` 在进程转 ZOMBIE 前关闭整个 fd 表，保证
  子进程退出后写端立即归零、父进程 `sink` 能读到 EOF；fd 读写遇到
  `PIPE_WOULD_BLOCK` 每 10 ms `thread_sleep(1)` 重试。
- `user/lib.h` 增加 `user_pipe/user_dup/user_dup2/user_pipe_count`；
  `user/shell.c` 输出改走 fd1，新增 `sink`、`split_cmd/run_command/
  run_pipeline/run_redirect`，命令循环识别 `|` 和 `>`，`cache` 增加 `pipes`。
- `test_fd.c` 增加 pipe 基本读写、64 B 满/空、`PIPE_WOULD_BLOCK`、写端关闭
  EOF、读端关闭写失败、clone 引用计数、dup/dup2、close_all 归零断言；
  `Makefile` 增加 `PIPE_OBJ`，host `test_fd` 链接 `fd.c + pipe.c`。

范围：

- pipe 是 4 个静态对象、每个 64 B；fd 表 8 槽。没有命名 pipe、`O_NONBLOCK`
  和 `poll/select`。
- `|` 只支持一段，右侧固定 `sink`，否则 shell 直接拒绝；没有并发命令组、
  引号、转义和多段管道。
- `>` 目标必须是已有可写文件，不 truncate，旧尾部保留；本步当时没有 `<`
  （F003.16 已补）和 `>>`。
- `dup2` 只接 pipe 场景需要的 fd0/fd1；fork 复制端点引用，但不共享打开文件
  描述；没有 `SIGPIPE`、信号和进程家族树。

验收：

```bash
cd src/kernel/fortuna
make
make test
```

`make test` 输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

`.user` 为 `0x2a3a`（10810 B），12 KiB 链接断言通过，余 1478 B。
`kernel.elf` 53,404 B，`llvm-size` text 34,920 / data 80 / bss 478,032 /
dec 513,032。

无盘 QEMU 输入 `ps/cache/cat /README | sink/cache/echo PIPELINE-DONE/
cat /README | sink/cache/ps/exec /exec`：

```text
fortuna> cache
cache hits 0 misses 0 writes 0 pipes 0
fortuna> cat /README | sink
This image has no block device yet.
Files live in kernel .rodata via ramfs.
pipe: pid 2 code 0
fortuna> cache
cache hits 0 misses 0 writes 0 pipes 0
...
fortuna> cat /README | sink
...
pipe: pid 3 code 0
fortuna> cache
cache hits 0 misses 0 writes 0 pipes 0
fortuna> ps
0 0 0 READY UNUSED 0
1 1 7 RUNNING RUNNING 393
fortuna> exec /exec
exec: U-mode program from ramfs
```

`/README` 76 B 超过 64 B pipe 容量，验证了写满阻塞/唤醒和 EOF；两次管道后
`pipes 0`，`ps` 只剩 idle 和 shell，说明 pipe、线程槽、vm 和 PCB 均已回收。

legacy 带盘 QEMU 输入 `cat /README > /disk/hello.txt/cache/cat /README | sink/
cat /README > /README/cache/cat /README | sink/ps/exec /exec`：重定向打印
`redirect: fd1 -> /disk/hello.txt`，`cache hits 155 misses 4 writes 76 pipes 0`；
只读目标 `/README` 报 `redirect: not writable: /README`；管道 `pid 2/3 code 0`；
`ps` BLK 485；`exec` 正常。modern 带盘同样 `v2`、`files 4`、写入 76 字节、
`pipes 0` 和 `exec` 正常，`ps` BLK 492。三模式均无 panic。

## F003.3 信号 pending、kill 与默认终止

状态：已完成；Windows host 测试、WSL 构建、QEMU RV32 `virt` 无盘/legacy 带盘/
modern 带盘通过。

实现：

- `process.h` 增加 `FORTUNA_SIGINT/KILL/TERM/CHLD` 和 1..31 上限；`struct
  process` 增加 `pending`、`last_sig`，分配/清零时复位。
- `process.c` 增加 `process_signal_can_send()`、`process_signal_send()`、
  `process_signal_next()`、`process_signal_pending/last/clear()`。发送只置位，
  `next` 取最低位并清掉；权限是“自己或直接子进程”，ZOMBIE 目标拒绝。
- `syscall.c` 增加 `SYS_KILL=32`、`SYS_SIG_PENDING=33`、`SYS_SIG_LAST=34`、
  `SYS_SLEEP=35`。`kill` 的 `sig=0` 只探活，19（SIGSTOP）和 32+ 拒绝；目标
  BLOCKED 时唤醒。`SYS_EXIT` 给父进程置 SIGCHLD，`SYS_WAIT` 回收后清除。
- `trap.c` 在返回 U-mode 前取 pending：SIGCHLD 丢弃，其余按默认动作终止，
  `exit_code=0x80000000|sig`，关闭 fd 表，给父进程置 SIGCHLD，再
  `sched_exit_current()` 让调度器切走。S-mode 嵌套返回不投递。
- `user/lib.h` 增加 `user_kill/user_sig_pending/user_sig_last/user_sleep`；
  `user/shell.c` 增加 `spawn/kill/wait/sig`，`wait` 解码退出码高位的信号号。
- `test_process.c` 增加 pending 置位、最低位顺序、非法号、ZOMBIE 拒绝、
  自/子/无关进程权限和 clear 断言。
- 用户代码从三页扩到四页：`VM_USER_CODE_SIZE=0x4000`，栈移到
  `0x81004000..0x81004fff`，`USER_END=0x81005000`，`linker.ld` 断言
  `.user_end <= 0x81004000`。BSS 因每槽多一页代码增加 64 KiB。

范围：

- 没有用户 handler、`sigaction/sigreturn`、屏蔽字、嵌套投递、信号栈。
- 没有 `SIGPIPE`、`SIGSTOP/SIGCONT`、进程组、会话和作业控制。
- `kill` 不能发给祖先进程或无关进程；信号只在返回 U-mode 时投递，
  内核态长循环不会被打断。
- 父进程先退出时子进程没有 reparent（F003.4 补上）；SIGCHLD 只置 pending，
  不提供 `siginfo`、排队计数或自动回收。

验收：

```bash
cd src/kernel/fortuna
make
make test
```

`make test`：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

F003.3 当时 `.user` 为 `0x33b3`（13235 B），四页 16 KiB 断言通过，余 3149 B；
`.user.text 10706`、`.user.rodata 2493 + 36`。`kernel.elf` 62,824 B，
`llvm-size` text 38,182 / data 80 / bss 543,696 / dec 581,958 / hex 8e146。

无盘 QEMU 输入 `spawn/ps/kill 2 15/ps/wait 2/spawn/kill 3 2/ps/wait 3/sig/ps`：

```text
fortuna> spawn
spawn: pid 2
fortuna> ps
0 0 0 READY UNUSED 0
1 1 7 RUNNING RUNNING 93
2 2 7 BLOCKED BLOCKED 1
fortuna> kill 2 15
kill: pid 2 sig 15
fortuna> ps
2 2 7 ZOMBIE ZOMBIE 1
fortuna> wait 2
wait: pid 2 code 2147483663 sig 15
fortuna> spawn
spawn: pid 3
fortuna> kill 3 2
kill: pid 3 sig 2
fortuna> ps
3 2 7 ZOMBIE ZOMBIE 1
fortuna> wait 3
wait: pid 3 code 2147483650 sig 2
fortuna> sig
sig: pending 0 last 17
fortuna> ps
0 0 0 READY UNUSED 0
1 1 7 RUNNING RUNNING 541
```

两次 `spawn` 的子进程都在 `SYS_SLEEP(1200)` 里 BLOCKED；`kill` 唤醒后分别在
返回 U-mode 时按 SIGTERM(15)、SIGINT(2) 默认终止，退出码为 `0x8000000f` 和
`0x80000002`。`wait` 回收并清除 SIGCHLD，`ps` 最后只剩 idle 和 shell。
legacy/modern 带盘同样通过，分别打印 `v1/v2`、`files 4`，`ps` BLK 544/544，
无 panic。F003.2 的 `cat /README | sink` 和 `exec /exec` 也做了回归。

## F003.4 进程家族树与孤儿 reparent

状态：已完成；Windows host 测试、WSL 构建、QEMU RV32 `virt` 无盘/legacy 带盘/
modern 带盘通过，F003.3/F003.2 回归通过。

实现：

- `process.h` 增加 `FORTUNA_INIT_PID=1u`；`process.c` 增加
  `process_reparent_children()`、`process_reparent_orphans()`、
  `process_parent_pid()`。前者只移动直接子进程，孙进程保持原父；返回移动
  数量，`new_parent==parent` 或无效参数返回 -1。`process_reparent_orphans()`
  选 PID 1；PID 1 是退出者本身、UNUSED 或 ZOMBIE 时新父置 0。
- `SYS_EXIT` 在保存退出码后、`notify_parent()`/关闭 fd 前调用
  `process_reparent_orphans(p)`；`trap.c` 的信号默认终止路径同样先 reparent
  再关 fd、通知父进程。正常退出和 `kill` 退出都覆盖。
- `syscall.h`/`user/lib.h` 增加 `SYS_PROC_PPID=36`。dispatch 用
  `sched_thread_pid(a0)` 找线程槽绑定的 PID，再 `process_find()` +
  `process_parent_pid()` 返回父 PID；无父/无效槽返回 0。
- `syscall.c` 的 `SYS_SLEEP` 在进入 `thread_sleep()` 前检查 pending，已有
  SIGCHLD 之外的信号直接返回，避免“kill 已置位、目标随后才 sleep”造成丢唤醒。
  `SYS_WAIT` 的无限睡眠改为 1 tick 重查，兜住 `waiting_child` 已置位但线程
  尚未 BLOCKED 时子进程退出的窗口。
- `user/shell.c` 增加 `ppid [pid]` 和 `orphan [child-sig]`。`orphan` 用匿名
  pipe 同步父/子：子进程 fork 孙进程、写同步字节，然后按参数决定 `exit(0)`
  或 `sleep(1200)` 等待父进程 `kill`；父进程 `wait` 子进程后按 `ppid==1`
  找孙进程，打印 PID/ppid，发 SIGINT 并 `wait`。`child-sig` 只接受 1..31，
  拒绝 0、19 和 32+。`skip_spaces(arg)` 的调用点加空参数保护，`orphan`/
  `ppid` 不带参数不再解引用 0。
- `test_process.c` 增加 `test_reparent()`：PID 1 常量、直接子进程移动、
  孙进程不随父移动、PID 1 收养、`new_parent==parent`/无效参数返回 -1、
  `new_parent=0` 清父，以及 PID 1 自己退出时直接子进程 parent 归 0。

范围：

- 只移动直接子进程，不做进程组/会话；没有作业控制、前后台和 `SIGHUP`。
- `kill` 仍只允许自己或直接子进程，所以 shell 能操作被收养的孙进程，但
  祖先进程不能反向发信号。
- 没有父 PID 缓存或 `getppid()` 独立 syscall；`SYS_PROC_PPID` 按线程槽现算。
- `SYS_WAIT` 的 1 tick 重查是窄窗口兜底，不是超时；正常唤醒仍由
  `notify_parent()` 立即完成。

验收：

```bash
cd src/kernel/fortuna
make -B
make test
```

`make test`：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

链接后 `.user` 为 `0x3e90`（16016 B），四页 16 KiB 断言通过，余 368 B；
输入对象 `.user.text 13082`、`.user.rodata 3038 + 36`。`kernel.elf` 63,768 B，
`llvm-size` text 41,474 / data 80 / bss 543,696 / dec 585,250 / hex 8ee22。

无盘 QEMU 输入 `orphan/orphan 15/ppid 1/cache/ps`：

```text
fortuna> orphan
orphan: child 2 forked 3
orphan: child 2 code 0
orphan: adopted 3 ppid 1
orphan: adopted 3 code 2147483650 sig 2
fortuna> orphan 15
orphan: child 4 forked 5
orphan: child 4 code 2147483663 sig 15
orphan: adopted 5 ppid 1
orphan: adopted 5 code 2147483650 sig 2
fortuna> ppid 1
ppid: pid 1 ppid 0
fortuna> cache
cache hits 0 misses 0 writes 0 pipes 0
fortuna> ps
PID TID PRI TSTATE PSTATE BLK
0 0 0 READY UNUSED 0
1 1 7 RUNNING RUNNING 243
```

第一条 `orphan` 的子进程正常 `exit(0)`，第二条用 SIGTERM(15) 终止子进程；
两条路径都把孙进程 reparent 到 PID 1，父进程都能按 `ppid 1` 找到并
`kill(SIGINT)` + `wait`，退出码 `0x80000002`（2147483650）。`cache pipes 0`
说明匿名 pipe 两端释放；`ps` 最后只剩 idle 和 shell。`BLK` 是进入 BLOCKED
的次数，随 tick 抖动。legacy/modern 带盘分别打印 `v1/v2`、
`cache hits 4 misses 3 pipes 0`，`ps` BLK 247 左右（随 tick 抖动），无 panic。

## F003.5 用户信号 handler 与 sigreturn

状态：已完成；Windows host 测试、WSL 构建、QEMU RV32 `virt` 无盘/legacy 带盘/
modern 带盘通过，F003.4/F003.3/F003.2 回归通过。

实现：

- `process.h` 增加 `FORTUNA_SIG_DFL=0`、`FORTUNA_SIGSTOP=19`、
  `FORTUNA_SIGFRAME_MAGIC=0x53494746` 和 `struct signal_frame`。帧为
  `magic + regs[31] + sepc + sstatus`，共 136 B；`regs[0..30]` 对应 x1..x31，
  `regs[1]` 是原用户 sp。`struct process` 增加 `sig_handler[32]` 和
  `in_handler`，原先的 `reserved` 字段被 `in_handler` 取代；进程分配/释放
  都清零 handler 表和 `in_handler`。
- `process.c` 增加 `signal_handlers_clear()`、`process_signal_peek()`、
  `process_sigaction()`、`process_signal_handler()`、`process_signal_inherit()`、
  `process_signal_reset()`、`process_signal_enter/leave/in_handler()`。
  `sigaction` 拒绝信号 0、32+、`SIGKILL(9)`、`SIGSTOP(19)`；handler 必须是
  `0x81000000..0x81003fff` 内且 2 B 对齐的用户代码地址，`0` 表示 `SIG_DFL`。
- `syscall.h`/`user/lib.h` 增加 `SYS_SIGACTION=37`、`SYS_SIGRETURN=38`；
  用户库增加 `struct user_sigframe`、`SIG_DFL`、`SIGSTOP`、`user_sighandler`、
  `user_sigaction()`、`user_sigreturn()`。
- `syscall.c` 增加 `user_stack_range_ok()`、`sys_sigaction()` 和
  `sys_sigreturn()`。`sigreturn` 要求指针在用户栈 `0x81004000..0x81004fff`、
  4 B 对齐、magic 正确；保存的 `sepc` 在用户代码页且 2 B 对齐，保存的 sp 在
  用户栈范围。恢复时强制 `sstatus=SPIE|SUM`，不直接信任帧里的 sstatus。
- `trap.c` 增加 `deliver_handler()`：在用户栈上按 16 B 向下对齐构造
  `signal_frame`，把原 regs/sepc/sstatus 存进去，然后令 `a0=sig`、
  `a1=帧指针`、`sp=帧`、`sepc=handler`，返回 U-mode 执行 handler。
  handler 返回前调用 `user_sigreturn(frame)`，内核恢复被信号打断的上下文。
  `deliver_signals()` 改为接收 `trap_frame`：有 handler 走 handler；无 handler
  或 handler 构造失败走原默认终止（reparent、关闭 fd、通知父进程）。
  `SIGKILL` 优先于其他 pending 信号，永远走默认终止；`in_handler` 非 0 时，
  除 `SIGKILL` 外不再投递新信号，pending 留到 `sigreturn` 后再次返回 U-mode。
- `sys_fork()` 调用 `process_signal_inherit()` 复制 handler 表，但子进程
  `in_handler=0`；`sys_exec()` 成功替换镜像后调用 `process_signal_reset()`
  清空 handler 表并清 `in_handler`，pending 不清。`SYS_SLEEP` 仅在没有
  SIGCHLD handler 时排除 SIGCHLD；注册了 SIGCHLD handler 后，sleep 入口
  不再排除 SIGCHLD。
- `user/sigtest.c` 是独立的 `/sigtest` U-mode 测试程序，避免继续挤 shell 的
  16 KiB 用户代码预算。Makefile 增加 `sigtest` 的编译、链接、objcopy、xxd
  和 blob 对象；`ramfs.c` 注册 `/sigtest`，当前 5 个 ramfs 文件。
- `test_process.c` 增加 `test_signal_handler_state()`：覆盖 handler 注册/复位、
  非法信号和非法 handler 地址、31 号信号边界、fork 继承、exec 复位语义、
  `enter/leave/in_handler`、`peek` 不消费 pending 等。

范围：

- 只做最小用户 handler：注册、投递、从 handler 返回；没有屏蔽字、
  `SIG_IGN`、`SA_RESTART`、备用信号栈、嵌套异步抢占和 `SIGPIPE`。
- `SIGSTOP` 只拒绝注册 handler，不实现真正的 stop/continue；`SIGCHLD`
  默认仍丢弃，注册 handler 后才投递。
- `in_handler` 是单层“正在 handler”标志，不是完整阻塞位图；handler 内再次
  收到非 SIGKILL 信号会延迟到 `sigreturn` 后，不嵌套。
- 帧只允许落在用户栈；handler 内 `fork/exec` 的 frame 关系没有专门建模。
  用户 handler 必须通过 `user_sigreturn()` 返回，直接 `ret` 会跳到 0。

验收：

```bash
cd src/kernel/fortuna
make -B
make test
```

`make test`：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

链接后 shell `.user.text 13082`、`.user.rodata 3038 + 36`，合计 16,156 B
（`0x3f1c`），16 KiB 预算余 228 B。`sigtest.bin` 2,018 B。`kernel.elf`
68,704 B，`llvm-size` text 43,008 / data 2,104 / bss 545,744 / dec 590,856 /
hex 90408。

无盘 QEMU 输入 `exec /sigtest`：

```text
fortuna> exec /sigtest
sigtest: start
sigtest: handler 1 queued
sigtest: handler 2
sigtest: PASS calls 2 pending 0
sigtest: chld
sigtest: SIGCHLD PASS calls 1
```

SIGINT 阶段先注册 handler，再 `kill(self, SIGINT)`；handler 内再次
`kill(self, SIGINT)`，因为 `in_handler` 非 0，第二次投递被延迟，`sigreturn`
后回到 U-mode 才进入第二个 handler。SIGCHLD 阶段注册 handler 后 `fork`，
子进程正常退出，父进程 `sleep` 返回后进入 SIGCHLD handler，`wait` 回收并
确认 `pending 0`、`last_sig=SIGCHLD`。legacy/modern 带盘同样打印
`v1/v2`、`files 4` 和两段 PASS，无 panic。

回归：F003.4 的 `orphan/orphan 15/ppid 1/cache/ps` 输出不变，孤儿仍被
PID 1 收养；F003.3 的 `wait 2 code 2147483663 sig 15`、
`wait 3 code 2147483650 sig 2`、`sig: pending 0 last 17` 不变；F003.2 的
pipe/重定向/`exec /exec` 不变。

## F003.6 信号屏蔽字与 SIG_IGN

目标：在 F003.5 最小 handler 上补每进程信号屏蔽字和 `SIG_IGN`，让进程能
暂时挡住信号、忽略信号，并在解除屏蔽后回到 U-mode 时投递。不做 `SA_RESTART`、
备用信号栈、`sigpending/sigsuspend/sigwait`、嵌套 handler、`SIGPIPE` 和进程组。

ABI 与语义：

- `struct process` 增加 `sig_blocked`，bit `sig-1` 对应 1..31 号信号。
  `process_alloc`/`process_clear` 清零；`fork` 复制父进程 `sig_blocked`；
  `exec` 保留屏蔽字，只清 handler 表。
- `FORTUNA_SIG_IGN=1`。`sigaction` 接受 `SIG_DFL(0)`、`SIG_IGN(1)`，其他
  非零 handler 仍必须在用户代码页且 2 B 对齐；`SIGKILL/SIGSTOP` 不允许注册。
- `SYS_SIGPROCMASK=39`：`a0=how`（`SIG_BLOCK=0`、`SIG_UNBLOCK=1`、
  `SIG_SETMASK=2`）、`a1=mask`、`a2=oldp`。`oldp=0` 不返回旧掩码；非 0
  必须是用户栈上的 4 B 可写地址。成功返回 0，失败 -1。
- 掩码只保留 1..31 位；`SIGKILL/SIGSTOP` 在 `BLOCK/SETMASK` 时被强制
  清掉，不能真正屏蔽。`SIGKILL` 投递仍优先且永远默认终止。
- 投递入口用 `process_signal_peek_unblocked()` 跳过 blocked 位；被屏蔽信号
  留在 pending，解除后下一次返回 U-mode 再投递。`SIG_IGN` 在投递时清掉
  pending 并继续处理下一条（F003.11 后改为信号生成时丢弃）；`SIGCHLD` 在
  `SIG_DFL` 或 `SIG_IGN` 下丢弃。
- `SYS_SLEEP` 用 `pending & ~sig_blocked` 判断，`SIGCHLD` 在 `SIG_DFL` 或
  `SIG_IGN` 下不打断睡眠。

实现：

- `process.h` 增加 `FORTUNA_SIG_IGN`、`FORTUNA_SIG_BLOCK/UNBLOCK/SETMASK`、
  `sig_blocked`，以及 `process_signal_peek_unblocked/process_signal_mask/
  process_signal_mask_set` 声明。
- `process.c` 在分配、清槽、fork 继承处处理 `sig_blocked`；`sigaction`
  接受 `SIG_IGN`；`mask_set` 校验 `how`，清不可屏蔽位，按 BLOCK/UNBLOCK/
  SETMASK 计算；`process_signal_reset` 只清 handler，不动 mask。
- `syscall.h/user/lib.h` 增加 `SYS_SIGPROCMASK=39`、`SIG_IGN`、`SIG_BLOCK/
  SIG_UNBLOCK/SIG_SETMASK` 和 `user_sigprocmask(how, mask, oldp)`。
- `syscall.c` 增加 `sys_sigprocmask`：校验 `how` 和用户栈 `oldp`，写旧掩码，
  dispatch 接 39；`sys_sleep` 把 blocked 位排除，并按 SIGCHLD handler 决定
  是否排除 SIGCHLD。
- `trap.c` 改用 `process_signal_peek_unblocked`，`SIG_IGN` 直接消费并继续。
- `user/sigtest.c` 增加 `SIG_IGN` 和 block/unblock 两段；`test_process.c`
  增加 `test_signal_mask_state()`，覆盖 mask 设置、不可屏蔽位、raw/unblocked
  peek、fork 继承、exec 保留 mask、非法 how/指针和 SIG_IGN 注册/复位。

范围：

- `in_handler` 仍延迟所有非 SIGKILL 信号，不自动屏蔽当前信号；没有
  `SA_RESTART`、`sigpending/sigsuspend/sigwait`、备用信号栈、嵌套异步抢占、
  `SIGPIPE` 和 `SIGSTOP/SIGCONT`。
- `SIGKILL/SIGSTOP` 只保证不能注册 handler、不能真正屏蔽；`SIGSTOP` 没有
  stop/continue。
- `oldp` 只允许用户栈地址，因为当前只有栈页可写；代码页是 RX。

验收：

```bash
cd src/kernel/fortuna
make -B
make test
```

`make test`：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

链接后 shell `.user.text 13082`、`.user.rodata 3038 + 36`，合计 16,156 B
（`0x3f1c`），16 KiB 预算余 228 B。`sigtest.elf` text 3,475 B，`sigtest.bin`
3,479 B。`kernel.elf` 69,060 B，`llvm-size` text 43,452 / data 3,564 /
bss 545,808 / dec 592,824 / hex 90bb8。

无盘 QEMU 输入 `exec /sigtest`：

```text
sigtest: start
sigtest: ignore
sigtest: blocked
sigtest: block handler
sigtest: mask PASS
sigtest: handler 1 queued
sigtest: handler 2
sigtest: PASS calls 2 pending 0
sigtest: chld
sigtest: SIGCHLD PASS calls 1
```

SIGTERM 阶段注册 `SIG_IGN` 后 `kill(self, SIGTERM)`，不终止且 `pending 0`。
SIGINT 阶段 `SIG_BLOCK` 后 `kill(self, SIGINT)`，handler 不运行、pending 只有
SIGINT 位；`SIG_UNBLOCK` 后 handler 在返回 U-mode 时运行并清空 pending。
legacy/modern 带盘同样打印 `v1/v2`、`files 4` 和全部 PASS，无 panic。

回归：F003.5 的 SIGINT 延迟投递和 SIGCHLD handler 不变；F003.4 的
`orphan/orphan 15/ppid 1/cache/ps` 输出不变，孤儿仍被 PID 1 收养；F003.3 的
`wait 2 code 2147483663 sig 15`、`wait 3 code 2147483650 sig 2`、
`sig: pending 0 last 17` 不变；F003.2 的 pipe/重定向/`exec /exec` 不变。

## F003.7 无读端 pipe 与 SIGPIPE

目标：在 F003.6 的信号基础上补“向没有读端的匿名 pipe 写入”这一条路径。
写端在读者全部关闭后收到 `SIGPIPE(13)`：默认终止；`SIG_IGN` 下写返回 -1
（F003.17 已改为 `EPIPE(-32)`）；
有 handler 时在返回 U-mode 时进入；被屏蔽时留在 pending。本步当时不做
`EPIPE` 返回码（F003.17 已补）、`SA_RESTART`、非 pipe fd 的 SIGPIPE、
`SIGSTOP/SIGCONT` 和进程组。

ABI 与语义：

- 不新增 syscall。`SYS_FD_WRITE` 在 pipe 无读端时返回 -1（F003.17 后为
  `EPIPE(-32)`），并给当前进程置
  `SIGPIPE`；`SIGPIPE` 默认退出码是 `0x8000000d`。
- `pipe.h` 本步增加内部 `PIPE_NO_READER=-3`；`pipe_write` 在 `readers==0` 时返回
  该码，`fd_write` 透传。F003.17 把该值改为公开 `EPIPE(-32)`。
- `pipe_write` 先检查 `readers==0`，再检查缓冲区空间；读者关闭后即使 pipe
  满，写端下一次重试也得到 `PIPE_NO_READER`，而不是 `PIPE_WOULD_BLOCK`。
- `SIGPIPE` 走既有统一投递：默认动作终止；`SIG_IGN` 投递时清 pending 并继续；
  `sig_blocked` 屏蔽时留在 pending，解除后下一次返回 U-mode 终止/投递。
- `SYS_EXEC` 的正文上限仍是 4092 B；`sigtest` 已接近该上限，因此 SIGPIPE
  用独立 `/pipetest`，不改 `sigtest`。

实现：

- `process.h` 增加 `FORTUNA_SIGPIPE 13u`；`user/lib.h` 增加 `SIGPIPE 13u`。
- `pipe.h/pipe.c` 增加 `PIPE_NO_READER` 并在无读端时返回。
- `syscall.c` 的 `sys_fd_write` 检测 `PIPE_NO_READER`，调用
  `process_signal_send(process_current(), FORTUNA_SIGPIPE)`，向用户返回 -1
  （F003.17 后改为 -32）。
- `ramfs.c` 注册 `/pipetest`；`Makefile` 增加 pipetest 的编译、链接、
  objcopy、xxd 和 blob 规则，并链接进内核。
- `user/pipetest.c`：父进程 `SIGPIPE=SIG_IGN`，关闭读端写，确认 -1（F003.17
  后为 -32）且 pending 0；再 fork 子进程，子进程 `SIGPIPE=SIG_DFL`、关闭
  读端写，父进程关闭两端并 `wait`，确认 `0x8000000d`。
- `test_fd.c` 把无读端写的预期从 -1 改为 `PIPE_NO_READER`。

范围：

- 当时没有 `EPIPE` 返回码（F003.17 已补）、`SA_RESTART`、部分写后的补发、
  非 pipe fd 的 SIGPIPE、
  `sigpending` 查询或 `sigsuspend`。
- 写端只按 `sys_fd_write` 的 10 ms 轮询发现读者关闭，没有 pipe 专用等待队列
  唤醒。
- `SIGPIPE` 默认路径只通过子进程 `wait` 验证；父进程只验证 `SIG_IGN`。

验收：

```bash
cd src/kernel/fortuna
make -B
make test
```

`make test`：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

链接后 shell `.user` 16,156 B（`0x3f1c`），16 KiB 余 228 B。`sigtest.elf`
text 3,475 B，`sigtest.bin` 3,479 B；`pipetest.elf` text 1,299 B，
`pipetest.bin` 1,303 B。`kernel.elf` 69,288 B，`llvm-size` text 43,506 /
data 4,872 / bss 545,808 / dec 594,186 / hex 9110a。

无盘 QEMU 输入 `exec /sigtest` 仍输出 F003.6 的十行；另一个输入
`exec /pipetest`：

```text
pipetest: ignore
pipetest: default
```

F003.17 后第一行改为 `pipetest: ignore EPIPE`。

legacy v1 和 modern v2 带盘分别打印 `v1`/`v2`、`files 4`，两段输出相同，
无 panic。

回归：F003.6 的 `/sigtest` 输出不变；F003.5 的 SIGINT 延迟投递和 SIGCHLD
不变；F003.4 的 `orphan/orphan 15/ppid 1/cache/ps` 不变；F003.3 的
`wait 2 code 2147483663 sig 15`、`wait 3 code 2147483650 sig 2`、
`sig: pending 0 last 17` 不变；F003.2 的 pipe/重定向/`exec /exec` 不变。

## F003.8 原子屏蔽字等待与 sigsuspend

状态：已完成（QEMU `virt`，无盘 / legacy v1 / modern v2）。

实现：

- `syscall.h`/`user/lib.h` 增加 `SYS_SIGSUSPEND=40` 和
  `user_sigsuspend(mask)`。
- `syscall.c` 的 `sys_sigsuspend` 保存旧掩码，用 `SIG_SETMASK` 替换
  `mask`，每 tick 检查 `pending & ~sig_blocked`；发现可投递信号后恢复旧
  掩码并返回 -1。
- `signal_wakeup_pending` 遍历所有未屏蔽 pending：`SIG_IGN` 和默认忽略的
  SIGCHLD 先清 pending 再继续，真实 handler、默认终止和 SIGKILL 结束等待。
  SIGINT 和 SIGTERM 同时 pending 时也要先清掉被忽略的 SIGTERM，不能提前
  return 留下 pending。
- 信号不在 `SIGSUSPEND` 里消费，仍由返回 U-mode 的统一路径投递；handler
  运行 `sigreturn` 后回到下一条用户指令，`a0=-1`。
- 新增 `user/suspendtest.c`：父进程 `fork` 后睡 20 tick，再给子进程发
  SIGTERM/SIGINT；子进程 `SIGTERM=SIG_IGN`、`SIGINT` 有 handler、
  屏蔽 SIGTERM 后 `user_sigsuspend(0)`，验证忽略信号不打断、handler
  calls 1、pending 0、last SIGINT、旧掩码恢复，父进程 `wait` 到 0。
- `ramfs.c` 注册 `/suspendtest`；`Makefile` 增加 suspendtest 的
  raw/elf/body/bin/blob 规则并链接进内核。

范围：

- 没有 `sigpending`、`sigwait`、`SA_RESTART`、EINTR、备用信号栈、超时
  或错误码；`SIGSUSPEND` 除无效进程外总返回 -1。`sigpending` 已由
  F003.9 补成只读查询，`sigwait` 由 F003.10 补上。
- 等待用 1 tick 轮询，没有专用等待队列；信号由 `sys_kill` 唤醒。
- `kill` 仍只允许自己或直接子进程；测试用父进程发信号给子进程，不依赖
  子进程向父进程发送。
- `SIGSUSPEND` 的 mask 和 `SIGPROCMASK` 一样只保留 1..31 位，强制清掉
  SIGKILL/SIGSTOP 位。

验收：

```bash
cd src/kernel/fortuna
make -B
make test
```

`make test`：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

链接后 shell `.user` 16,016 B（`0x3e90`），16 KiB 余 368 B；对象段
`.user.text 13082 + .user.rodata 3074` 求和为 16,156 B，链接合并后输出
16,016 B。`sigtest.elf` text 3,475 B，`sigtest.bin` 3,479 B；
`pipetest.elf` text 1,299 B，`pipetest.bin` 1,303 B；
`suspendtest.elf` text 1,680 B，`suspendtest.bin` 1,684 B。`kernel.elf`
73,748 B，`llvm-size` text 43,818 / data 6,560 / bss 545,808 / dec 596,186 /
hex 918da。

无盘 QEMU 输入 `exec /suspendtest`：

```text
suspendtest: PASS
```

legacy v1 和 modern v2 带盘分别打印 `v1`/`v2`、`files 4`，`/suspendtest`
同样 PASS，无 panic。

回归：F003.7 的 `/pipetest` 两行不变；F003.6 的 `/sigtest` 十行不变；
F003.4 的 `orphan/orphan 15/ppid 1/cache/ps` 不变；F003.3 的
`wait 2 code 2147483663 sig 15`、`wait 3 code 2147483650 sig 2`、
`sig: pending 0 last 17` 不变；F003.2 的 pipe/重定向/`exec /exec` 不变。

## F003.9 blocked pending 查询与 SIGPENDING

状态：已完成（QEMU `virt`，无盘 / legacy v1 / modern v2）。

实现：

- `syscall.h`/`user/lib.h` 增加 `SYS_SIGPENDING=41` 和
  `user_sigpending(u32 *set)`；`a0` 是用户栈上的 4 B 可写指针。
- `syscall.c` 增加 `sys_sigpending`：检查当前进程、非空指针和
  `user_stack_range_ok`，把 `pending & sig_blocked` 写入 `*set`，成功返回 0；
  无效进程、空指针或越界指针返回 -1。
- 查询只读，不消费信号，也不清理 ignored pending；`SIGKILL/SIGSTOP` 不能
  进入屏蔽字，结果里不会出现。它不改变调度状态，等待仍是 `SIGSUSPEND`。
- `/sigtest` 在 SIGINT block 阶段增加 `pending PASS`：先验证空指针返回 -1，
  再用栈上 `u32` 读回 SIGINT 位；原 ignore、block/unblock、延迟投递和
  SIGCHLD 四段保留。

范围：

- 没有 `sigwait`、没有“等待并原子取走集合中的信号”、没有 `SA_RESTART`、
  EINTR、备用信号栈、超时或 errno；`sigwait` 由 F003.10 另补。
- 只允许用户栈上的输出指针，因为当前代码页 RX，只有栈页可写。
- F003.9 时查询只读、不消费，也不主动清理 ignored pending，因此“被忽略且
  被屏蔽”的位可能在查询中短暂出现；F003.11 已把 `SIG_IGN` 丢弃前移到信号
  生成时，并清掉改成忽略前的同号 pending。
- 查询不区分 `SIG_DFL`、`SIG_IGN` 和真实 handler，只按 blocked 位过滤。

验收：

```bash
cd src/kernel/fortuna
make -B
make test
```

`make test`：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

无盘 QEMU 输入 `exec /sigtest` 输出：

```text
sigtest: start
sigtest: ignore
sigtest: blocked
sigtest: pending PASS
sigtest: block handler
sigtest: mask PASS
sigtest: handler 1 queued
sigtest: handler 2
sigtest: PASS calls 2 pending 0
sigtest: chld
sigtest: SIGCHLD PASS calls 1
```

legacy v1 和 modern v2 带盘分别打印 `v1`/`v2`、`files 4`，同一输入通过，
无 panic。

尺寸：shell `.user` 仍是 16,016 B（`0x3e90`），16 KiB 余 368 B；
`sigtest.elf` text 3,805 B，`sigtest.bin` 3,809 B（含 4 B `FEXE` 头），
正文 3,805 B，距 4092 B 正文上限余 287 B；`pipetest.bin` 1,303 B，
`suspendtest.bin` 1,684 B；`kernel.elf`
73,772 B，`llvm-size` text 43,876 / data 6,892 / bss 545,808 / dec 596,576 /
hex 91a60。

回归：`/suspendtest` 仍 `suspendtest: PASS`；`/pipetest` 两行不变；
`orphan`/`orphan 15` 均为 `adopted ... ppid 1`；`spawn` + `kill 2 15` +
`wait 2` 得 `code 2147483663 sig 15`，第二次 `code 2147483650 sig 2`，
`sig: pending 0 last 17`；pipe `pid 2/3 code 0`、`PIPELINE-DONE`、
重定向的 `redirect: not writable` 和 `exec /exec` 正常。

## F003.10 等待并原子取走 blocked pending 与 SIGWAIT

状态：已完成（QEMU `virt`，无盘 / legacy v1 / modern v2）。

实现：

- `syscall.h`/`user/lib.h` 增加 `SYS_SIGWAIT=42` 和
  `user_sigwait(u32 set, u32 *sig)`；`a0=set`，`a1` 是用户栈上的 4 B 可写指针。
- `process.c` 增加 `process_signal_take(p, set)`：只扫描 `pending & set`，
  取最低信号号，清对应 pending 位并更新 `last_sig`；其他 pending 位不动。
  无效/未用/ZOMBIE 进程、空集合返回 0。内核单核，检查与清除之间不切进程，
  因此是原子的。
- `sys_sigwait` 先检查当前进程、非空集合、`set` 全部落在 `sig_blocked` 内、
  非空 `sig` 和 `user_stack_range_ok`。集合未屏蔽、空指针、越界指针或无效
  进程返回 -1，避免把本该投递到 handler 的信号偷走。
- 等待循环先 `process_signal_take`；没有命中时用
  `signal_wakeup_pending` 检查其他可投递的非 ignored 信号（含 SIGKILL），
  有就返回 -1，让返回 U-mode 的统一路径处理；否则 `thread_sleep(1)` 轮询。
  取到后把信号号写到用户栈 `u32`，返回 0；屏蔽字不变，handler 不运行。
- `ramfs`/Makefile 增加独立 `sigwaittest`，注册为 `/sigwaittest`。
- host `test_process.c` 增加 `process_signal_take` 的选择、最低位优先、
  空集合、无效进程和 ZOMBIE 用例。

范围：

- 没有 `sigwaitinfo`、超时、`errno`、`SA_RESTART`、EINTR、备用信号栈、
  信号队列或实时信号；标准信号仍是 32 位 pending，重复发送只保留一位。
- `set` 必须全部被屏蔽，未屏蔽时直接返回 -1；不模拟 POSIX 对未屏蔽集合的
  “未定义行为”。
- `SIGKILL/SIGSTOP` 不能进入屏蔽字，因此不能作为 `set` 的有效成员。
- F003.10 时 pending 模型会保留 ignored pending，blocked 的 ignored 信号也
  可能被 `sigwait` 取走；F003.11 已在信号生成时丢弃，这个偏差已消除。

验收：

```bash
cd src/kernel/fortuna
make -B
make test
```

`make test`：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

无盘 QEMU 输入 `exec /sigwaittest` 输出：

```text
sigwaittest: wait PASS
sigwaittest: take PASS
sigwaittest: mask PASS
sigwaittest: PASS
```

父进程睡 20 tick 后给子进程发 SIGINT。子进程先验证空集合、未屏蔽集合和
空输出指针返回 -1；屏蔽 SIGINT 后验证坏栈指针返回 -1，再阻塞等待父进程的
信号并取走。第二段给自己发 SIGINT，验证已有 pending 的立即取走。两段都
确认 pending 0、`last SIGINT` 和 handler 未运行；最后读回屏蔽字仍是 SIGINT 位。
legacy v1 和 modern v2 带盘分别打印 `v1`/`v2`、`files 4`，同一输入通过，
无 panic。

尺寸：shell `.user` 仍是 16,016 B（`0x3e90`），16 KiB 余 368 B；
`sigwaittest.elf` text 2,320 B，`sigwaittest.bin` 2,324 B（含 4 B `FEXE` 头），
正文距 4092 B 上限余 772 B；`sigtest.bin` 3,809 B，`pipetest.bin` 1,303 B，
`suspendtest.bin` 1,684 B；`kernel.elf` 78,352 B，`llvm-size` text 44,344 /
data 9,220 / bss 545,808 / dec 599,372 / hex 9254c。

回归：`/sigtest` 11 行不变；`/suspendtest` 仍 `suspendtest: PASS`；
`/pipetest` 两行不变；`orphan`/`orphan 15` 均为 `adopted ... ppid 1`；
`wait 2` 得 `code 2147483663 sig 15`，`wait 3` 得
`code 2147483650 sig 2`，`sig: pending 0 last 17`；pipe
`pid 2/3 code 0`、`PIPELINE-DONE`、重定向的 `redirect: not writable`
和 `exec /exec` 正常。

## F003.11 SIG_IGN 生成期丢弃与 pending 清理

状态：已完成（QEMU `virt`，无盘 / legacy v1 / modern v2）。

目标：消除 F003.9/F003.10 记录的偏差——被 `SIG_IGN` 忽略的信号原本会先进入
pending，直到投递或 `SIGSUSPEND` 检查才清，导致 blocked 查询和 `sigwait`
仍可能看到或取走它。本任务不加 syscall，只收紧发送和设置动作。

实现：

- `process_signal_send` 先看目标进程该信号的 handler。若为 `FORTUNA_SIG_IGN`，
  清掉同号 pending、记录 `last_sig` 后返回 0；不置 pending，也不唤醒等待者。
  `SYS_KILL`、`SIGPIPE` 和 SIGCHLD 的发送都走这条统一路径。
- `process_sigaction` 在把某信号设置成 `SIG_IGN` 时清掉该信号已有 pending；
  设置 `SIG_DFL` 或真实 handler 不清理。
- `SIG_LAST` 仍记录最近一次发送，因此 `/sigtest` 的忽略段检查保持不变；变化
  只在 pending，ignored 信号在 blocked 时也不再留下位。
- `user/pipetest.c` 的忽略段在 `SIGPIPE=SIG_IGN` 后先 `SIG_BLOCK` SIGPIPE，
  再关闭读端写；旧模型会留下 blocked pending，新模型应立即为 0，解除屏蔽
  后再确认仍为 0。输出行不变。
- `test_process.c` 增加三段：已有 SIGTERM pending 改成 `SIG_IGN` 后清位；
  忽略状态下再发送不置位；改回 `SIG_DFL` 后再次发送恢复 pending。

范围：

- 只改变每进程 `SIG_IGN` 的 pending 语义；没有新的进程字段、syscall 或 ABI。
- 没有信号队列、实时信号、`SIGSTOP/SIGCONT`、备用信号栈或 `SA_RESTART`。
- 忽略判断按目标进程当前 handler，不做进程组或会话级广播。

验收：

```bash
cd src/kernel/fortuna
make -B
make test
```

`make test`：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

无盘、legacy v1、modern v2 三种 QEMU 输入 `exec /pipetest` 均输出：

```text
pipetest: ignore
pipetest: default
```

F003.17 后第一行改为 `pipetest: ignore EPIPE`。

legacy 打印 `virtio-blk: ... v1 sectors 2048`、modern 打印 `v2`，两者都
`fortunafs: mounted /disk, files 4`，无 panic。

尺寸：shell `.user` 仍 16,016 B（`0x3e90`），16 KiB 余 368 B；
`pipetest.elf` text 1,604 B，`pipetest.bin` 1,608 B（含 4 B `FEXE` 头），
正文距 4092 B 上限余 2,488 B；`sigtest.bin` 3,809 B，`suspendtest.bin`
1,684 B，`sigwaittest.bin` 2,324 B；`kernel.elf` 78,352 B，`llvm-size`
text 44,404 / data 9,524 / bss 545,808 / dec 599,736 / hex 926b8。

回归：`/sigtest` 仍 11 行，含 `pending PASS` 和 `SIGCHLD PASS`；
`/sigwaittest` 四行 PASS；`/suspendtest` 仍 PASS；`/pipetest` 两行不变。
shell 回归 `orphan`/`orphan 15` 均 `adopted ... ppid 1`，`wait 2` 得
`code 2147483663 sig 15`、`wait 3` 得 `code 2147483650 sig 2`、
`sig: pending 0 last 17`；pipe `pid 2/3 code 0`、`PIPELINE-DONE`、legacy
重定向 `redirect: fd1 -> /disk/hello.txt` 和 `exec /exec` 正常，无 panic。

## F003.12 EINTR 与 SA_RESTART

状态：已完成（QEMU `virt`，无盘 / legacy v1 / modern v2）。

目标：此前阻塞路径基本是 `thread_sleep(1)` 轮询，信号只在返回 U-mode 前投递，
没有可打断点；单独做 `SA_RESTART` 没有挂载位置。本任务先让阻塞系统调用在
可投递信号到达时返回 `-3`，再由 `sigreturn` 按信号注册时的 flags 决定是否
重执行原 `ecall`。

实现：

- `process.h` 的 `signal_frame` 增加 `restart_pc/restart_a0/flags`，从 136 B
  增到 148 B；`struct process` 增加 `sig_flags[32]`、`active_sig`、
  `restart_pc/restart_a0` 和 `restart_valid`。
- `process_sigaction_flags()` 只接受 `FORTUNA_SA_RESTART=1`；`SIG_DFL/SIG_IGN`
  时 flags 清 0。旧 `process_sigaction()` 转调 flags=0。新增
  `SYS_SIGACTION_FLAGS=43`。
- `process_signal_interrupt_pending()` 只返回“现在会打断”的信号：`SIGKILL`
  优先且不受 `in_handler` 影响；`in_handler` 内其他信号延迟；屏蔽、
  `SIG_IGN`、默认/忽略的 `SIGCHLD` 不算。
- `sys_fd_read/sys_fd_write` 先做一次非阻塞访问，只有 `PIPE_WOULD_BLOCK` 才
  进入阻塞循环；之后每轮先查信号，命中返回 `-3`。`sys_wait` 先回收 ZOMBIE，
  再在 sleep 前查；`sys_sleep` 进入前和醒来后都查；`tty_read_line` 先看输入
  队列，为空才查。这样已有数据、普通文件和未阻塞写不会被 pending 信号误伤。
- `trap_handler` 在 `ecall` 前把原始 `a0` 存进 `frame->pad[0]`（`pad[1]` 仍存
  内核栈顶）；`sepc += 4` 后若返回 `-3`，记录 `restart_pc/restart_a0`。
  `deliver_handler` 把它们和该信号 flags 写进用户信号帧。
- `sys_sigreturn` 校验 `restart_pc` 在用户代码范围且偶数；若当前 handler 的
  信号带 `SA_RESTART`，把 `sepc` 指回 `ecall`、恢复原始 `a0` 重执行；否则
  保留 `-3`。最后清 restart 记录。
- 新增 `/restarttest`：用 `SIGCHLD` 打断父进程 pipe read。子进程睡 5 tick 后
  关闭写端并退出；flags=0 时第一次 read 得 `-3`、handler 一次，第二次读到
  EOF；`SA_RESTART` 时同一个 read 自动重启后读到 EOF。测试程序不放可变全局，
  避免 `.bss` 落在 RX 用户代码页触发 store page fault。

范围：

- 只覆盖 `SYS_FD_READ/WRITE`（已进入 `PIPE_WOULD_BLOCK`）、`SYS_WAIT`、
  `SYS_SLEEP` 和 TTY 行读；`SIGSUSPEND`/`SIGWAIT` 仍是轮询等待。
- `SA_RESTART` 只重启原始 `ecall`，不恢复用户局部变量，也没有 `ERESTARTSYS`
  内部返回；F003.12 当时没有备用信号栈、信号队列、`SIGSTOP/SIGCONT` 或
  进程组，备用信号栈由 F003.13 补上，`SIGSTOP/SIGCONT` 由 F003.14 补上。

验收：

```bash
cd src/kernel/fortuna
make -B
make test
```

`make test`：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

无盘、legacy v1、modern v2 三种 QEMU 输入 `exec /restarttest` 均输出：

```text
restarttest: start
restarttest: handler
restarttest: EINTR PASS
restarttest: handler
restarttest: SA_RESTART PASS
restarttest: PASS
```

回归：`/sigtest` 11 行含 `pending PASS`、`SIGCHLD PASS calls 1`；`/pipetest`
两行；`/suspendtest` 输出 `suspendtest: PASS`；`/sigwaittest` 四行 PASS；
`ls` 含 `/restarttest 1128 bytes`；`ps` 显示 idle 和 PID 1，无 panic。

尺寸：shell `.user` 仍 16,016 B（`0x3e90`），16 KiB 余 368 B；
`restarttest.bin` 1,128 B（含 4 B `FEXE` 头）；`sigtest.bin` 3,809 B，
`pipetest.bin` 1,608 B，`suspendtest.bin` 1,684 B，`sigwaittest.bin` 2,324 B；
`kernel.elf` 79,064 B，`llvm-size` text 45,046 / data 10,656 / bss 548,048 /
dec 603,750 / hex 93666。

## F003.13 备用信号栈与 SA_ONSTACK

状态：已完成（QEMU `virt` 无盘启动）。

目标：F003.12 的 handler 始终在被打断的普通用户栈上运行。若 handler 本身
很深或普通栈已接近耗尽，继续压栈会溢出到不可写区域。本任务增加备用信号栈，
让注册了 `SA_ONSTACK` 的 handler 在独立区间运行，并在 `sigreturn` 后回到原栈。

实现：

- `FORTUNA_SA_ONSTACK=2`，`process_sigaction_flags()` 接受
  `SA_RESTART|SA_ONSTACK`，设成 `SIG_DFL/SIG_IGN` 时 flags 清 0。
- `struct process` 增加 `sig_alt_base/sig_alt_size/sig_alt_valid/sig_alt_active`，
  复用原 `reserved[2]` 位置；`signal_handlers_clear()`、`process_clear()`、
  `process_signal_reset()` 都清空。
- `process_signal_altstack_set/get/active`：`base=size=0` 关闭；非空区间要求
  16 B 对齐、`size >= FORTUNA_SIG_ALT_MIN=256`、完全落在唯一可写用户栈页
  `0x81004000..0x81005000` 内；active 时拒绝修改。
- `process_signal_inherit()` 复制 base/size/valid，子进程 active=0。
- `process_signal_enter_alt(p,sig,on_alt)` 替代原 `process_signal_enter`；
  `process_signal_leave` 同时清 `sig_alt_active`。
- 新增 `SYS_SIGALTSTACK=44`：`a0=base`、`a1=size`、`a2=oldp`。`oldp` 非空时
  必须是用户栈上两个 `u32` 的可写范围，成功写回旧 base/size。
- `deliver_handler` 取该信号 flags；带 `SA_ONSTACK` 且备用栈有效时把
  `sp = base + size`，148 B 信号帧放在备用栈顶，否则退回 `frame->regs[1]`
  的普通栈；`sf->flags` 写完整 flags，`sigreturn` 恢复 `regs[1]` 回原栈。
- 新增 `/altstacktest`：配置 `0x81004000 + 0x800` 备用栈，SIGINT handler
  带 `SA_ONSTACK`，根据信号帧地址判断实际栈，把 `sigreturn` 恢复的 `a0`
  写成不同标记；关闭备用栈后再发 SIGINT，验证普通栈回退。测试程序不放
  可变全局，避免 `.bss` 落在 RX 用户代码页触发 store page fault。

范围：

- 备用栈没有独立用户页，只能落在现有唯一可写用户栈页内；不支持
  `SS_AUTODISARM`、`SS_ONSTACK/SS_DISABLE` 状态字查询、嵌套 handler、
  `SIGSTOP/SIGCONT` 或进程组。
- 用户信号帧仍为 148 B，handler ABI 不变；未配置备用栈时带 `SA_ONSTACK`
  也只是回退普通栈，不报错。

验收：

```bash
cd src/kernel/fortuna
make -B
make test
```

`make test` 仍输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

QEMU 输入 `exec /altstacktest`：

```text
altstack: start
altstack: config PASS
altstack: handler on alt
altstack: alt PASS
altstack: handler normal
altstack: fallback PASS
altstack: PASS
```

回归：`/restarttest` 完整 PASS；`/sigtest` 11 行含 `pending PASS`、
`SIGCHLD PASS calls 1`；`/pipetest` 两行；`/suspendtest` 输出
`suspendtest: PASS`；`/sigwaittest` 四行 PASS；`ls` 含
`/altstacktest 844 bytes`；`ps` 正常，无 panic。

尺寸：shell `.user` 仍 16,016 B（`0x3e90`），16 KiB 余 368 B；
`altstacktest.bin` 844 B（含 4 B `FEXE` 头）；`restarttest.bin` 1,128 B，
`sigtest.bin` 3,809 B，`pipetest.bin` 1,608 B，`suspendtest.bin` 1,684 B，
`sigwaittest.bin` 2,324 B；`kernel.elf` 83,684 B，`llvm-size` text 45,682 /
data 11,504 / bss 548,176 / dec 605,362 / hex 93cb2。

## F003.14 SIGSTOP/SIGCONT 与 STOPPED

状态：已完成（QEMU `virt` 无盘启动）。

目标：F003 剩余项中 `SIGSTOP/SIGCONT` 最自包含。它复用现有 pending 位图、
线程状态机和 `sched_request()`，让父进程能冻结一个正在 sleep 的子进程、
观察 STOPPED、再恢复或直接终止，不需要新增页表、syscall 或进程组字段。

实现：

- `FORTUNA_SIGCONT=18`；进程状态在 `PROCESS_ZOMBIE=5` 后追加
  `PROCESS_STOPPED=6`，线程状态在 `THREAD_ZOMBIE=4` 后追加
  `THREAD_STOPPED=5`，既有数值不变。
- `process_transition_allowed` 允许 READY/RUNNING/BLOCKED -> STOPPED 和
  STOPPED -> READY/ZOMBIE，不允许 STOPPED -> RUNNING；`process_state_name(6)`
  返回 `"stopped"`。`set_thread_state` 增加
  `THREAD_STOPPED -> PROCESS_STOPPED`，`sched_state_name` 增加 `"STOPPED"`。
- `sched_stop_process(p)`：绑定线程 READY/RUNNING/BLOCKED 时置
  `THREAD_STOPPED`，`sched_request()` 请求切换；已达 STOPPED 返回 0，
  ZOMBIE/无绑定/无效返回 -1，新冻结返回 1。
- `sched_continue_process(p)`：只把 `THREAD_STOPPED` 放回 READY 并请求调度，
  未停止返回 0；恢复不直达 RUNNING，也不恢复原 BLOCKED 原因。
- `sys_kill` 接受 19/18/9：19 清 pending SIGSTOP 位后冻结，返回 -1 仅当
  `sched_stop_process < 0`；18 和 9 先 `sched_continue_process`，18 再投递
  pending，9 再走致命信号，避免 STOPPED 进程收不到 SIGKILL。
- `deliver_signals` 兜底处理 pending 里的 SIGSTOP：清位、冻结并直接返回。
  SIGCONT 有 handler 时按普通信号投递，DFL/IGN 直接忽略。
- `process_signal_interrupt_pending` 把默认 SIGCONT 视为默认忽略，不打断阻塞
  系统调用；有 handler 时仍返回 SIGCONT，可打断并重启。
- `process_sigaction_flags` 继续拒绝 `SIGKILL/SIGSTOP`，SIGCONT 允许注册。
- 用户库 `SIGCONT 18u`；shell `state_name` 增加线程 5=STOPPED、
  `proc_state_name` 增加进程 6=STOPPED；`kill` 帮助改为
  `default 15, 18 cont, 19 stop`；`orphan` 允许 19。
- 新增 `/stopconttest`：无可变全局；父进程建 pipe、fork，等子进程装好
  SIGCONT handler 并写 `R` 后 `SIGSTOP`，睡 3 tick 按线程槽读 PSTATE 必须为
  6；`SIGCONT` 后确认脱离 6 且 handler 打印；再次 `SIGSTOP` 后直接
  `SIGKILL`，`wait` 期望 `0x80000009`。
- `Makefile` 接入 `stopconttest` 的 ELF/BIN/BLOB，`ramfs.c` 注册
  `/stopconttest`，VFS 使用 11/12 节点。
- `test_process.c` 增加 READY->STOPPED->READY、状态名字、DFL/handler
  SIGCONT 的打断判定、SIGSTOP 不可注册 handler 断言。

范围：

- 只冻结一个绑定线程和进程状态，不冻结同组其他进程；没有作业控制、
  进程组/会话、终端前台进程组和 `SIGTSTP/SIGTTIN/SIGTTOU`。
- STOPPED 不保存被冻结前的 READY/BLOCKED 原因；SIGCONT 后按 READY 重新
  竞争 CPU，原阻塞系统调用的内核栈循环自行重判。
- SIGSTOP 不进入 pending，不能注册 handler；SIGCONT 可注册 handler，
  DFL/IGN 时忽略。`kill` 仍只允许自己或直接子进程。

验收：

```bash
cd src/kernel/fortuna
make -B
make test
```

`make test` 输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

QEMU 输入 `exec /stopconttest`：

```text
stopconttest: start
stopconttest: child running
stopconttest: stopped PASS
stopconttest: child SIGCONT handler
stopconttest: cont PASS
stopconttest: kill stopped PASS
stopconttest: PASS
```

回归（各自单轮 QEMU）：`/restarttest` 完整 PASS；`/sigtest` 11 行含
`pending PASS`、`PASS calls 2 pending 0`、`SIGCHLD PASS calls 1`；
`/pipetest` 输出 `ignore`、`default`；`/suspendtest` 输出
`suspendtest: PASS`；`/sigwaittest` 四行 PASS；`/altstacktest` 全部 PASS。

尺寸：`kernel.elf` 84,388 B，`llvm-size` text 46,130 / data 13,128 /
bss 548,176 / dec 607,434 / hex 944ca；`stopconttest.bin` 1,617 B
（含 4 B `FEXE` 头）；shell `.user` 16,048 B，16 KiB 余 336 B
（`.user.text` 13,076 B、`.user.rodata` 3,064 + 44 B）。其它测试 bin 不变：
`sigtest.bin` 3,809 B，`pipetest.bin` 1,608 B，`suspendtest.bin` 1,684 B，
`sigwaittest.bin` 2,324 B，`restarttest.bin` 1,128 B，`altstacktest.bin` 844 B。

## F003.15 进程组与会话

状态：已完成（QEMU `virt` 无盘启动）。

目标：F003.14 之后，作业控制可以拆成“PGID/SID”和“终端前台组”两层。
本步只做第一层：把组和会话纳入进程描述符，提供最小查询/修改 syscall，
让 `kill` 能用 0/负 PID 向组广播，并用会话隔离限制跨会话发送。
不做控制终端、前后台和 `SIGTSTP/SIGTTIN/SIGTTOU`。

实现：

- `struct process` 增加 `pgid/sid`；`process_alloc()` 默认
  `pgid=sid=pid`，`process_clear()` 清零，`sys_fork` 成功后把子进程
  覆盖为父进程的 `pgid/sid`；`exec` 保留。
- `process_getpgid/getsid/setpgid/setsid`、`process_group_exists/session_exists`、
  `process_signal_can_send_group` 加进 `process.c`。组/会话没有独立对象，
  存在性靠扫描 16 个槽。
- `process_setpgid(p, pgid)` 拒绝会话组长（`pid==sid`）、不同会话的既有组、
  不存在的组；`pgid==p->pid` 允许新建组。`process_setsid(p)` 拒绝已是组长的
  进程，成功后 `sid=pgid=pid`。两者都只允许自己或直接子进程调用。
- 新增 `SYS_GETPGID=45`、`SYS_SETPGID=46`、`SYS_GETSID=47`、`SYS_SETSID=48`。
  `getpgid/getsid` 的 `a0=0` 表示自己；`setpgid` 的 `a1=0` 表示目标 PID。
- `sys_kill` 重写：`pid>0` 单进程、`pid==0` 当前组、`pid<0` 组 `-pid`；
  没有 `pid==-1` 全部进程扩展。组路径要求同会话，逐槽匹配 `pgid`、
  跳过 ZOMBIE，至少投递一个才返回 0。
- 抽出 `kill_deliver(p, sig)`，保留 F003.14 的 STOP/CONT/KILL 语义：
  SIGSTOP 清 pending 后冻结；SIGCONT 先解冻再投递；SIGKILL 先解冻再投递；
  `sig=0` 探活；BLOCKED 目标先唤醒。
- 新增 `/pgrptest`：无可变全局；A `setpgid(0,0)` 自建组，C `setsid()` 新会话，
  B `setpgid(0,A_pid)` 加入 A 组；pipe 同步后校验身份、会话组长不能改组；
  `kill(-A,19)` 后 A/B 为 PSTATE 6、C 不受影响，`18` 恢复；
  `kill(-C,9)` 跨会话返回 -1；`kill(-A,9)` 后 A/B 都 `0x80000009`。
- `Makefile` 接入 `pgrptest` 的 ELF/BIN/BLOB；`ramfs.c` 注册 `/pgrptest`；
  VFS `VFS_MAX_NODES=13`。
- `test_process.c` 增加 `test_process_groups()`：fork 继承、组存在性、自建组、
  加入组、无效组、会话组长拒绝、setsid、跨会话拒绝、组/单进程权限差异。

范围：

- 没有控制终端、终端前台组、`SIGTTIN/SIGTTOU/SIGTSTP` 和孤儿组规则；
  `wait` 不返回 STOPPED/CONTINUED 状态。F003.21 后来补了控制终端会话和
  前台组查询/设置，F003.25 又补了上述信号和 I/O 拦截；孤儿组规则仍未实现。
- `setpgid` 不检查子进程是否已 exec；`getpgid/getsid` 只允许自己或直接子进程，
  比 POSIX 更严格。
- 组信号逐进程投递，不是原子组操作；没有 `kill(-1, sig)` 的“所有进程”语义。

验收：

```bash
cd src/kernel/fortuna
make -B
make test
```

`make test` 输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

QEMU 输入 `exec /pgrptest`：

```text
pgrptest: start
pgrptest: group IDs PASS
pgrptest: group stop PASS
pgrptest: group cont PASS
pgrptest: session isolation PASS
pgrptest: group kill PASS
pgrptest: PASS
```

回归（各自单轮 QEMU）：`/restarttest` 完整 PASS；`/sigtest` 含
`pending PASS`、`PASS calls 2 pending 0`、`SIGCHLD PASS calls 1`；
`/pipetest` 输出 `ignore`、`default`；`/suspendtest` 输出
`suspendtest: PASS`；`/sigwaittest` 四行 PASS；`/altstacktest` 全部 PASS；
`/stopconttest` 完整 PASS。

尺寸：`kernel.elf` 89,548 B，`llvm-size` text 48,334 / data 16,160 /
bss 548,352 / dec 612,846 / hex 959ee；`pgrptest.bin` 3,026 B
（含 4 B `FEXE` 头）；shell `.user` 16,048 B，16 KiB 余 336 B
（`.user.text` 13,076 B、`.user.rodata` 3,064 + 44 B）。其它测试 bin 不变：
`sigtest.bin` 3,809 B，`pipetest.bin` 1,608 B，`suspendtest.bin` 1,684 B，
`sigwaittest.bin` 2,324 B，`restarttest.bin` 1,128 B，`altstacktest.bin` 844 B，
`stopconttest.bin` 1,617 B。

## F003.16 shell 输入重定向

状态：已完成（QEMU `virt` 无盘启动 + 带盘输出回归）。

目标：补 shell 的 `cmd < path`，把已有可读文件接到 fd0，命令结束后恢复
终端 stdin。不新增 syscall，复用 F003.2 的 `SYS_DUP/SYS_DUP2/SYS_OPEN`
和 fd 表。

实现：

- `user/shell.c` 行解析把 `|`、`>`、`<` 都当操作符；`op` 为 `<` 时调用
  `run_redirect(left, right, 0)`，`>` 传 1。
- `run_redirect(text, path, output)` 用 `target=output` 选择 fd1/fd0；
  `user_open(path, output)` 直接用 `FD_WRONLY=1`/`FD_RDONLY=0`。先
  `user_dup(target)` 保存，再打开、`user_dup2(fd,target)`、关闭原 fd、
  执行命令、恢复并关闭 saved。
- 输出路径保持 `redirect: fd1 -> <path>` 和 `redirect: not writable: <path>`；
  输入路径打印 `redirect: fd0 <- <path>` 和
  `redirect: not readable: <path>`；打开失败不执行命令。
- help 合并为 `cmd > p, cmd < p redirect stdout/stdin`，控制 shell 体积。
- `test_fd.c` 增加 `test_input_redirect()`：保存 fd0，打开 `/ro`，`fd_dup2`
  到 fd0，依次读到 A/B、C、D、EOF，再恢复 fd0 并确认 TTY 的 `TT` 可读。
- 没有新增 ramfs 程序、VFS 节点或 syscall；shell `.user` 仍是四页。

范围：

- 只接受已有可读文件，不支持 `>>`（F003.18 已补）、引号/转义、重定向组合和
  多段管道。
- `cat` 自己按路径打开文件，不用 fd0，验收必须用 `sink`。
- shell `.user` 只剩 80 B，新增命令或解析逻辑前必须先减体积。

验收：

```bash
cd src/kernel/fortuna
make -B
make test
```

`make test` 输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

QEMU 输入 `sink < /README`：

```text
fortuna> sink < /README
This image has no block device yet.
Files live in kernel .rodata via ramfs.
redirect: fd0 <- /README
fortuna>
```

QEMU 输入 `sink < /missing`：

```text
fortuna> sink < /missing
redirect: not readable: /missing
fortuna>
```

带盘回归 `cat /README > /disk/hello.txt` 仍输出
`redirect: fd1 -> /disk/hello.txt`；无盘回归 `exec /pgrptest` 仍完整 PASS。

尺寸：`kernel.elf` 89,612 B，`llvm-size` text 48,590 / data 16,160 /
bss 548,352 / dec 613,102 / hex 95aee；shell `.user` 16,304 B，16 KiB 余
80 B（`.user.text` 13,298 B、`.user.rodata` 3,103 + 44 B）。测试 bin 不变：
`pgrptest.bin` 3,026 B，`sigtest.bin` 3,809 B，`pipetest.bin` 1,608 B，
`suspendtest.bin` 1,684 B，`sigwaittest.bin` 2,324 B，`restarttest.bin`
1,128 B，`altstacktest.bin` 844 B，`stopconttest.bin` 1,617 B。

## F003.17 无读端 EPIPE

状态：已完成（host 单测、QEMU `virt` 无盘和管道/进程回归）。

目标：无读端 pipe 写仍投递 `SIGPIPE(13)`，但当 SIGPIPE 被忽略或屏蔽、进程
继续执行时，`SYS_FD_WRITE` 返回 `EPIPE(-32)`，不再统一返回 -1。

实现：

- `pipe.h` 把 `PIPE_NO_READER` 从 -3 改为 -32，`pipe_write` 保持无读端返回
  该值；`fd_write` 原样透传。
- `syscall.h` 增加 `FORTUNA_EPIPE(-32)`；`sys_fd_write` 检测到
  `PIPE_NO_READER` 后先投递 SIGPIPE，再把 `FORTUNA_EPIPE` 写入 `a0`。
- `user/lib.h` 增加 `EPIPE(-32)`；`pipetest.c` 的忽略段改断言 `EPIPE`，
  输出改为 `pipetest: ignore EPIPE`；默认 SIGPIPE 段的退出码仍是
  `0x8000000d`。
- `test_fd.c` 的满 pipe/无读端用例直接断言 `fd_write` 返回 -32，host 侧固定
  公开值。
- 不新增 syscall、ramfs 程序或 VFS 节点；shell 代码未改。

范围：

- 只覆盖匿名 pipe；零长度写仍返回 0，不生成 SIGPIPE。
- 错误码直接由 syscall 返回，没有 `errno` 全局变量或 `errno.h`。
- 默认 SIGPIPE 终止路径在返回用户态前结束进程，用户看不到 -32。
- 没有 `EPIPE` 的 `SA_RESTART`、部分写补发或非 pipe fd 语义。

验收：

```bash
cd src/kernel/fortuna
make test
make -B
```

`make test` 输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

QEMU `exec /pipetest`：

```text
pipetest: ignore EPIPE
pipetest: default
```

回归 `cat /README | sink` 仍输出两行 README 和 `pipe: pid 2 code 0`；
`exec /pgrptest`、`exec /stopconttest`、`exec /restarttest` 仍完整 PASS。

尺寸：`kernel.elf` 89,612 B，`llvm-size` text 48,590 / data 16,168 /
bss 548,352 / dec 613,110 / hex 95af6；shell `.user` 16,304 B，16 KiB 余
80 B。`pipetest.bin` 1,614 B（+6 B），`sigtest.bin` 3,809 B，
`pgrptest.bin` 3,026 B。

## F003.18 `>>` 追加重定向

状态：已完成（host 单测、QEMU `virt` 带盘验收和进程/管道回归）。

目标：shell 支持 `cmd >> path`，把命令的 fd1 追加到已有文件末尾，不截断
原内容；无盘 ramfs 的只读文件仍返回不可写错误。

实现：

- `fd.h` 增加 `FD_APPEND(4u)`，`fd_entry` 增加 `append` 字节；访问模式仍由
  低两位表示，`FD_APPEND` 只能与 `FD_WRONLY` 或 `FD_RDWR` 组合。
- `fd_open` 拒绝 `FD_APPEND|FD_RDONLY` 和未知标志；打开 append fd 时把
  offset 设到 `node->size`，并记录 `append=1`。
- `fd_write` 对 append fd 走 `vfs_append_node`，成功后把 `file->offset` 同步到
  新文件大小，普通写仍走 `vfs_write_node`。
- `vfs_append_node` 在底层写入成功后自行递增 `node->size`；
  `sys_vfs_append` 去掉重复的 `vfs_set_size`，避免尺寸被加两次。
- `entry_copy` 补上 `append` 复制。`fd_dup2` 走该函数，shell 的
  `user_dup2(fd, 1)` 原先会丢掉 append 语义；这是 QEMU 首次验收“打印成功但
  文件不变”的直接原因。
- `user/lib.h` 增加用户侧 `FD_APPEND`；shell parser 把 `>>` 识别为模式 2，
  `run_redirect` 用 `FD_WRONLY|FD_APPEND` 打开，并打印 `redirect: fd1 >>`。
- host `test_fd.c` 新增独立 append 节点 `/ap`、增长写回调、
  `vfs_append_node` stub 和 `test_open_append`，覆盖 offset=EOF、连续追加、
  `FD_RDWR|FD_APPEND` 读到 EOF、非法组合，以及 `dup2` 后 append 仍生效。
- 不新增 syscall、shell 命令或 ramfs 节点；帮助文本压缩为一行。

范围：

- append 只对已有普通文件生效；没有 `O_CREAT`，也不做 truncate/rename。
- 追加写入按 VFS 节点的底层 `write` 回调落盘；ramfs 只读节点在 `fd_open`
  阶段就被拒绝。
- `>>` 只支持单文件、单条命令，不支持多段管道、引号/转义或并发命令组。
- shell `.user` 只剩 48 B，后续任何解析器或帮助文本扩展都要先减体积。
- 已知限制：同一镜像连续执行两次 `cat /disk/hello.txt` 会在第二次输出末尾
  触发 `sched_on_trap` 缺页 panic；该问题在 F003.18 修复前已复现，和 `>>`
  写入路径无直接关系，未纳入本次提交范围。

验收：

```bash
cd src/kernel/fortuna
make test
make -B
```

`make test` 输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
```

QEMU 带盘：

```text
fortuna> echo APPEND-MARK >> /disk/hello.txt
redirect: fd1 >> /disk/hello.txt
fortuna> ls
/disk/hello.txt  1005 bytes
fortuna> cat /disk/hello.txt
...
APPEND-MARK
```

原始文件 991 B，追加后 1,005 B；`cat` 末尾出现 `APPEND-MARK`。无盘
`echo X >> /README` 输出 `redirect: not writable: /README`，没有 panic。

回归：`exec /pipetest` 输出 `pipetest: ignore EPIPE` 和
`pipetest: default`；`cat /README | sink` 仍输出两行 README 和
`pipe: pid 2 code 0`；`exec /pgrptest`、`exec /stopconttest`、
`exec /restarttest` 完整 PASS。

尺寸：`kernel.elf` 89,696 B，`llvm-size` text 48,692 / data 16,168 /
bss 548,352 / dec 613,212 / hex 95b5c；shell `.user` 16,336 B，16 KiB 余
48 B；shell object 16,476 B。

## F003.19 FortunaFS 普通文件删除

状态：已完成（host `test_vfs`、QEMU `virt` 带盘/无盘验收、构建和回归）。

目标：给已挂载的 FortunaFS 增加删除普通文件能力，删除后目录项压缩、inode
清零、VFS 槽释放，重启后文件不复活；不删除目录，也不动 ramfs 只读文件。

实现：

- `vfs.h/vfs.c` 增加 `vfs_unregister(path)`：去前导 `/` 精确匹配 used 节点，
  清零 `used/name/data/size/inode/read/write/truncate` 后返回 0，找不到 -1。
- `fortunafs.h/fortunafs.c` 增加 `remove_file()` 和 `fortunafs_remove()`。
  校验 mounted、`parse_disk_name`、`vfs_lookup` 且 `write != 0`；读 root inode
  后要求 `mode=DIR`、`blocks=1`、`direct[0]` 在数据区、`size<=512` 且
  `size%32==0`。扫描 32 B 目录项找目标，要求目标 inode `mode=FILE`、
  `blocks<=4`。
- 删除顺序：后续 32 B 项逐字节前移一项，末项清零，`root.size -= 32`；写回
  目录块并 `save_inode(root_inode)`；清零目标 inode 的
  `mode/size/blocks/direct` 并 `save_inode(ino)`；最后 `vfs_unregister()`。
- `syscall.h/syscall.c` 增加 `SYS_VFS_REMOVE=49` 和 `sys_vfs_remove()`：
  `copy_user_string` 到 `path[VFS_NAME_MAX+1]`，失败或底层失败写 `a0=-1`，
  成功写 0，dispatch 增加 case。
- `user/lib.h` 同步 49 并增加 `user_vfs_remove(path)`；新增
  `user/unlinktest.c`、ramfs `/unlinktest` blob 和 Makefile raw→elf→blob 规则。
- 新增 host `test_vfs.c` 和 Makefile `VFS_TEST`；`make test` 从两项变三项。
- VFS 容量从 13 提到 20。首次带盘验收时 ramfs 13 个文件已占满旧上限，
  `fortunafs_mount()` 在第一个磁盘项 `vfs_register_file` 失败并返回 -4，
  `/unlinktest` 创建失败；扩到 20 后 13 + 4 = 17 槽，留 3 个空槽。

范围与边界：

- 只删除 `/disk/<name>` 一层普通文件；目录 `/disk`、ramfs `/README`、不存在
  路径和未挂载磁盘都返回 -1。
- 不检查打开 fd；删除后旧 fd 仍存节点槽，但节点已清空，读写返回 -1。
- FFS1 无块位图，数据块靠 `block_in_use()` 扫描 inode 表自然释放；根目录
  inode 不回收。删除不是事务：目录块写成功而 inode 清零失败会留下不可见但
  占用的 inode。
- 没有 shell `rm` 命令；验收通过独立 `/unlinktest`，不占 shell 的 48 B 余量。

验收：

```bash
cd src/kernel/fortuna
make test
make -B
```

`make test`：

```text
fortuna process tests: OK
fortuna fd tests: OK
fortuna vfs tests: OK
```

带盘 QEMU：

```text
fortuna> exec /unlinktest
unlinktest: start
unlinktest: pair PASS
unlinktest: remove PASS
unlinktest: finish PASS
```

程序先创建 `unlink_a.txt` 和 `unlink_b.txt`，各写 4 B；删除 A 后 A 不可打开，
B 仍能读到 `BBBB`，覆盖中间目录项前移；再删 B。然后对 `unlink.txt` 做
创建/追加/删除/同名重建/再删除，两次删除后 `open` 都必须失败。开头还检查
`remove("/disk")`、`remove("/README")`、`remove("/disk/missing")` 都返回
非 0。删除完成后 `ls` 不再列出三个临时文件；重启 QEMU 后仍不在。

无盘 QEMU `exec /unlinktest` 输出 `unlinktest: start` 和
`unlinktest: pair create FAIL`，没有 panic。

回归：带盘 `exec /pgrptest`、`exec /stopconttest`、`exec /restarttest` 完整
PASS；`cat /disk/hello.txt | sink` 完整输出 1,005 B 和 `pipe: pid 2 code 0`；
`make test` 三项全 OK。

尺寸：`kernel.elf` 99,560 B，`llvm-size` text 51,730 / data 17,904 /
bss 548,720 / dec 618,354 / hex 96f72；`unlinktest.bin` 1,730 B；shell
`.user` 仍 16,336 B，16 KiB 余 48 B（本次未改 shell）。

## F003.20 FortunaFS 普通文件重命名

目标：在 F003.19 删除之后补同层重命名，让文件生命周期可以改名而不必复制
数据，同时保持 VFS 静态槽和磁盘 inode 不变。

实现：

- `vfs.h/vfs.c` 增加 `vfs_rename(old_path, new_path)`：去前导 `/`，校验新名
  不超过 23 字节，找到旧节点并确认新名没有被其他 used 节点占用；通过后直接
  改 `nodes[old_index].name`，不新增/释放槽，也不动
  `data/size/inode/read/write/truncate`。同名返回 0，缺失源/超长/目标冲突 -1。
- `fortunafs.h/fortunafs.c` 增加 `fortunafs_rename()`，入口转 `rename_file()`。
  它要求已挂载、两个路径都能 `parse_disk_name`、旧节点可写、新节点不存在；
  同名且旧节点存在时直接返回 0。根目录校验与删除相同：`mode=DIR`、`blocks=1`、
  `size<=512` 且 `size%32==0`，目标 inode 必须是 `FILE` 且 `blocks<=4`。
- 修改顺序：先 `vfs_rename(old,new)`，再清零目录项的 24 字节名字段、写入新
  长度/名字，最后 `block_write(root.direct[0])`。写块失败时
  `vfs_rename(new,old)` 回滚 VFS 名称并返回 -2；成功时不移动目录项、不改
  `root.size`、不写 root inode、不写 inode 表。
- `syscall.h/syscall.c` 增加 `SYS_VFS_RENAME(50)` 和 `sys_vfs_rename()`：
  依次 `copy_user_string` 两个路径到 `VFS_NAME_MAX+1` 缓冲，失败写 a0=-1，
  成功写 0。`user/lib.h` 增加 `SYS_VFS_RENAME` 和 `user_vfs_rename()`。
- 新增 `user/renametest.c`，ramfs 注册 `/renametest`；Makefile 增加
  raw/elf/body/bin/blob 规则和链接项。`test_vfs.c` 增加改名、旧名消失、
  指针不变、改回旧名、同名 no-op、缺失源和目标冲突。

范围与边界：

- 只在同一个 `/disk` 根目录内改名，不支持跨目录、目录重命名或覆盖已存在
  目标；名字仍受 24 字节上限。
- 不检查打开 fd；改名后旧 fd 仍指向同一个 VFS 节点，继续读写原文件。
- 改名不是事务：目录块写失败会回滚 VFS 名称，但底层设备已写后返回错误时
  重启后可能看到新名；没有 fsck/日志恢复。
- 没有 shell `rename` 命令；验收走独立 `/renametest`，不占 shell 的 48 B 余量。
- F003.20 时 VFS 上限保持 20；ramfs 当时 14 个文件，加干净磁盘 4 个文件共
  18 槽，余 2 槽。F003.21 增加 `/jobctltest` 后扩到 22，详见后节。

验收：

```bash
cd src/kernel/fortuna
make test
make -B
```

`make test` 三项 `fortuna process/fd/vfs tests: OK`。带盘 QEMU：

```text
fortuna> exec /renametest
renametest: start
renametest: pair PASS
renametest: persist PASS
renametest: finish PASS
```

程序把 `rename_a.txt` 的 `AAAA` 改成 `rename_b.txt`，旧名不可打开、新名可读，
追加 `BB` 后读到 `AAAABB`；同名返回 0，目标已存在时拒绝且源文件保持可读，
删除目标后再次改名成功。最后把 4 B `KEEP` 改成 `/disk/rename_final.txt` 留在
盘上。重启后 `ls` 为 5 个磁盘文件，`cat` 仍是 `KEEP`，旧名不出现。无盘
`exec /renametest` 输出 `renametest: start` 和 `renametest: create FAIL`，
没有 panic。

回归：带盘 `exec /unlinktest` 仍四项 PASS；`exec /pgrptest` 和
`exec /pipetest` 全 PASS；`echo APPEND-MARK >> /disk/hello.txt` 后
`ls` 为 1,005 B；`cat /disk/hello.txt | sink` 输出完整 1,005 B 和
`pipe: pid 2 code 0`。

尺寸：`kernel.elf` 104,340 B，`llvm-size` text 53,826 / data 20,280 /
bss 548,720 / dec 622,826 / hex 980ea；`renametest.bin` 2,371 B；`unlinktest.bin`
1,730 B；shell `.user` 仍 16,336 B，16 KiB 余 48 B。增幅主要来自新测试程序
正文和嵌入 blob。

## F003.21 控制终端与前台进程组

目标：让 PID 1 的终端会话成为控制终端，并提供最小前台进程组查询/设置；
本任务不做 `SIGTTIN/SIGTTOU/SIGTSTP` 和 TTY 前后台 I/O 拦截，这两项由
F003.25 补齐。

实现：

- `tty.h/tty.c` 增加 `console_session/console_fg_pgrp` 和
  `tty_claim_controlling(sid, pgid)`、`tty_foreground_pgrp(sid)`、
  `tty_set_foreground(sid, pgid)`。认领只允许第一次，参数为 0 或已认领返回
  -1；查询只对 console 会话返回前台组，否则 0；设置只允许 console 会话平移
  前台组。`tty_init()` 清零这两个值。
- `process.h/process.c` 增加 `process_group_in_session(pgid, sid)`：扫描非
  UNUSED/ZOMBIE 进程，要求组和会话同时匹配；用于拒绝已死组、跨会话组。
- `main.c` 在 `process_alloc()` 得到 shell 后调用
  `tty_claim_controlling(shell->sid, shell->pgid)`，之后才建立用户线程；shell
  的 fork/exec 继承该会话。
- `syscall.h/syscall.c` 增加 `SYS_TCGETPGRP(51)`/`SYS_TCSETPGRP(52)`。
  两者先检查 `a0` 在当前进程 fd 表里仍是 `FD_TYPE_TTY`；`tcget` 返回调用者
  会话的前台组，`tcset` 还要求 `pgid` 非 0 且
  `process_group_in_session(pgid, 调用者 sid)` 为真。成功只改
  `console_fg_pgrp`，不停止或唤醒进程。`user/lib.h` 增加
  `user_tcgetpgrp(fd)`/`user_tcsetpgrp(fd, pgid)`。
- 新增 `user/jobctltest.c`，ramfs 注册 `/jobctltest`；Makefile 增加
  raw/elf/body/bin/blob 规则和链接项。`test_process.c` 增加
  `process_group_in_session()` 的同会话、跨会话和不存在组断言。

范围与边界：

- 只实现控制会话、前台组查询/设置和 `setsid` 解绑；`tcsetpgrp` 不检查调用
  组是否后台，不产生 `SIGTTOU`；TTY 读写不检查前后台，不产生 `SIGTTIN`。
- 没有 `SIGTSTP`、作业表、后台任务、`wait` 的 STOPPED/CONTINUED 状态和孤儿
  组规则；console 固定为 PID 1，shell 退出/重启后不会重新认领。
- 前台组只影响查询值，不改变调度、信号投递或 fd 读写。
- ramfs 加 `/jobctltest` 后为 15 个文件，加干净磁盘 4 个共 19 槽；
  `VFS_MAX_NODES` 从 20 扩到 22，留 3 槽。F003.19 的 `/unlinktest` 需要同时
  创建两个文件，扩容量后回归恢复通过。

验收：

```bash
cd src/kernel/fortuna
make test
make -B
```

`make test` 三项 `fortuna process/fd/vfs tests: OK`。带盘和无盘 QEMU 输出
相同：

```text
fortuna> exec /jobctltest
jobctltest: start
jobctltest: query PASS
jobctltest: child foreground PASS
jobctltest: session PASS
jobctltest: finish PASS
```

程序先确认 fd0/fd2 的前台组是 shell 的 `pgid`，fd9、pipe fd、`pgid=0` 和
9999 都返回 -1；再用 `dup` 保存 fd0 后关闭它，确认 `tcget`/`tcset` 都 -1，
恢复 fd0 后再次查询成功。子进程 A 自建组后，父进程切前台组到 A，A 经 pipe
放行后查询到自己的组，父进程再切回；子进程 B `setsid()` 后
`tcget`/`tcset` 都 -1，父进程跨会话设置也 -1。

回归：带盘 `exec /unlinktest` 的 pair/remove/finish 全 PASS，`exec /renametest`
的 pair/persist/finish 全 PASS；无盘 `exec /pgrptest` 的组 ID、STOP/CONT、
会话隔离、组 KILL 全 PASS。磁盘恢复基线后 SHA256 仍为
`6F9B7B9C66D0E62BF20E48484829AC24247E252BF0CB2B60F4F20AEA1156D129`。

尺寸：`kernel.elf` 104,956 B，`llvm-size` text 54,360 / data 22,648 /
bss 548,832 / dec 625,840 / hex 98cb0；`jobctltest.bin` 2,362 B；shell
`.user` 仍 16,336 B，16 KiB 余 48 B。增幅来自 tty/process/syscall 代码和
嵌入的验收 blob。

## F003.22 U-mode trap 栈顶漂移修复

状态：已完成（QEMU `virt` 回归）。

根因：

- `arch/riscv/trap.S` 的 U-mode 入口把 `pad[1]` 写成
  `sp + TF_SIZE + STASH_SIZE`，多加了 16 B 的用户 stash。
- 返回前把 `pad[1]` 写回 `sscratch`，下一次 trap 的 `sp` 就比上次高 16 B。
- 内核栈顶每次 U-mode 陷入上漂 16 B，最终从 `stacks[1]` 漂到
  `stacks[7]` 末尾，覆盖紧邻的 `current_thread`，触发
  `scause=13` 的低地址 load page fault。

实现：

- 改成 `sp + TF_SIZE`，`pad[1]` 等于该线程内核栈顶。
- `arch/riscv/README.md` 记录“不要加 stash”的栈布局不变量。

验收：

- 连续 8 次 `cat /disk/long.txt` 不再 panic。
- `ps`、`fork`、`uptime`、`cat /README`、`cache` 正常。
- `exec /sigtest` 全 PASS；`exec /jobctltest` 全 PASS。
- `make test` 三组 OK。

提交：`cc7ca2f fix(fortuna): 修复 U-mode trap 内核栈顶漂移`。

边界：这是 trap 栈布局 bug，不是缺页处理缺失；用户态真实页错误仍未处理。

## F003.23 用户页错误投递 SIGSEGV

状态：已完成（QEMU `virt` 回归）。

实现：

- `trap.c` 识别 `scause=12/13/15`。S-mode 页错误继续 `panic_code`；
  U-mode 页错误打印 `scause/code/stval/sepc/pid/tid`，然后投递
  `SIGSEGV(11)`。
- 默认动作终止，退出码为 `0x8000000b`；用户 handler 可捕获。
- handler 运行中再次 fault、SIGSEGV 被屏蔽或设为 `SIG_IGN` 时，直接按默认
  动作终止，避免故障指令反复重入。`process_sigaction_flags()` 拒绝把
  SIGSEGV 设为 `SIG_IGN`。
- 新增 `/faulttest`：两个子进程访问未映射的 `0x81006000`，分别验证默认
  终止和 handler `exit(77)`。

验收：

- `exec /faulttest`：
  - 默认子进程：`scause=13 stval=2164285440 sepc=2164261130 pid=2 tid=2`，
    父进程 `wait` 得到 `sig 11`；
  - handler 子进程：`scause=13 stval=2164285440 sepc=2164261468 pid=3 tid=2`，
    handler 打印后退出 77；
  - 最后 `faulttest: PASS`。
- `exec /sigtest` 全 PASS；`exec /jobctltest` 全 PASS。
- `make test` 三组 OK。

提交：`8064c00 feat(fortuna): 用户页错误投递 SIGSEGV`。

边界：这不是按需分页或 COW；页错误只投递信号，不补页。S-mode 页错误仍然
panic，用户地址空间仍是四页代码加一页栈；guard page 由 F003.24 补上。

## F003.24 用户栈 guard page

状态：已完成（QEMU `virt` 回归）。

实现：

- 用户布局改为代码 `0x81000000..0x81003fff`、guard
  `0x81004000..0x81004fff`、栈 `0x81005000..0x81005fff`，栈顶为
  `0x81006000`。
- `vm.c` 仍只映射代码四页和栈页，guard 对应的二级页表项保持 0；`fork`
  复制五页用户页，guard 仍是空洞。
- `syscall.c` 的用户指针校验拆成代码区和栈区两段，guard 不属于任何一段；
  `user_string_ok()` 逐字节校验，路径字符串跨到 guard 时直接返回失败，不会
  让内核先读再触发 S-mode 页错误。
- `linker.ld` 增加 `0x81004000..0x81005000` 的 `.user_guard` NOLOAD 段；
  `.user_stack` 移到 `0x81005000`。
- `sigaltstack` 的合法区间随之移到 `0x81005000..0x81006000`；
  `/altstacktest` 改用 `0x81005000 + 0x800`。
- `/faulttest` 增加第三个子进程访问 `0x81004000`，验证 guard 也按
  `SIGSEGV` 默认动作终止；handler 子进程仍访问 `0x81006000`。

验收：

- `exec /faulttest`：
  - `stval=2164285440`（`0x81006000`）默认终止，`wait` 得到 sig 11；
  - `stval=2164277248`（`0x81004000`）guard 默认终止，`wait` 得到 sig 11；
  - handler 子进程 `stval=2164285440`，打印 `faulttest: handler` 后退出 77；
  - 最后 `faulttest: PASS`。
- `exec /sigtest` 全 PASS；`exec /altstacktest` 全 PASS；
  `exec /jobctltest` 全 PASS。
- `cat /README`、`ps` 正常；`make test` 三组 OK。

提交：`a7947a8 feat(fortuna): 增加用户栈 guard page`。

边界：guard 只拦住代码页和栈之间的越界，不是完整地址空间隔离；仍没有
COW、按需分页和用户堆增长。shell `.user` 当前 16,336 B，距 guard 只剩
48 B，扩 shell 代码前必须先压缩。

## F003.25 TTY 前后台作业控制信号

状态：已完成（QEMU `virt` 回归）。

实现：

- 新增 `SIGTSTP(20)`/`SIGTTIN(21)`/`SIGTTOU(22)`，内核和用户侧常量同步；
  `FORTUNA_SIG_MAX` 仍是 31，pending/屏蔽位图不需要扩容。
- 三个信号的默认动作从“终止”改成 `PROCESS_STOPPED`；`SIG_IGN` 仍跳过，
  用户 handler 仍按原有用户栈投递。
- `tty.c` 增加 `tty_process_is_foreground()`：没有控制终端、或进程不属于
  控制会话时放行；属于控制会话但不在前台 `pgid` 时，读投 `SIGTTIN`、
  写投 `SIGTTOU`。
- `sys_read`/`sys_write`/`sys_fd_read`/`sys_fd_write` 在 TTY 读写被拦截时
  返回 `-3`；返回 U-mode 前 `deliver_signals()` 把进程停住。写拦截只在 fd
  类型是 TTY 时生效，pipe/普通文件不受影响。
- trap 入口在执行 `ecall` 前检查待决 `SIGKILL`，先投递并切走再执行系统调用。
  这修掉“STOPPED 进程恢复后立刻 `exit`，SIGKILL 输给退出码”的竞态。
- 新增 `/ttictest`：TTIN 子进程后台读 fd0、TTOU 子进程后台写 fd1、TSTP
  子进程由父进程发送；Makefile 新增 `TTICTEST_*` 规则，ramfs 注册
  `/ttictest`，VFS 仍是 23 槽、ramfs 十七个文件。

验收：

- `make all` 通过；`make test` 三组 OK。
- `exec /ttictest`：

```text
ttictest: start
ttictest: TTIN PASS
ttictest: TTOU PASS
ttictest: TSTP PASS
ttictest: PASS
```

- TTIN：子进程自建组后读 fd0，PSTATE=6；父进程 `SIGKILL` 后 `wait` 得到
  `0x80000009`。
- TTOU：子进程自建组后写 fd1，第一次返回 -3 并停住；父进程切前台组、
  `SIGCONT`，子进程重试写成功后通过 pipe 回报，父进程再切回自己的组。
- TSTP：父进程 `kill(20)` 停住子进程，`SIGCONT` 后 `SIGTERM` 终止，
  `wait` 得到 `0x8000000f`。
- 回归：`exec /sigtest`、`exec /stopconttest`、`exec /jobctltest`、
  `exec /faulttest`、`exec /altstacktest` 全部 PASS；`cat /README` 和 `ps`
  正常。
- 构建尺寸：`kernel.elf` 114,104 B；`llvm-size` text 60,060 / data 26,684 /
  bss 548,832 / dec 635,576 / hex 9b2b8；`ttictest.bin` 2,460 B。

提交：`f117132 feat(fortuna): 增加 TTY 前后台作业控制信号`。

边界：没有 shell `jobs/fg/bg`、作业表、`tcsetpgrp` 对后台调用者投
`SIGTTOU`；停止/继续仍靠显式 `kill`。TTY 读写仍用 1 tick 轮询，不是等待
队列。没有 COW、按需分页和用户堆增长。

## F003.26 用户代码段扩到五页

状态：已完成（QEMU `virt` 回归）。

动机：F003.25 之后 shell `.user` 为 16,336 B，四页代码上限 16,384 B，只剩
48 B。下一步 shell 作业表、`jobs/fg/bg` 需要静态空间，因此先把用户代码扩到
五页，guard 和用户栈各上移一页，不改页表结构。

实现：

- `vm.h` 的 `VM_USER_CODE_SIZE` 从 `0x4000` 改为 `0x5000`，派生宏变为：
  `VM_USER_CODE_END=0x81005000`、`VM_USER_GUARD_BASE=0x81005000`、
  `VM_USER_STACK_BASE=0x81006000`、`VM_USER_TOP=0x81007000`。
- `linker.ld` 的 `.user` 断言改为 `__user_end <= 0x81005000`；
  `.user_guard` 改为 `0x81005000`，`.user_stack` 改为 `0x81006000`。
- `vm.c` 继续用 `VM_USER_CODE_PAGES` 建二级表：第 0..4 项为代码 U|RX，
  第 5 项保持 0 作为 guard，第 6 项为栈 U|RW。每槽 `space_code` 从
  `0x4000` 增至 `0x5000`，`fork` 的深拷贝也随之复制五页代码。
- `/faulttest` 的 `FAULT_ADDR` 改为 `0x81007000`，`GUARD_ADDR` 改为
  `0x81005000`；`/altstacktest` 的 `ALT_BASE` 改为 `0x81006000`，大小仍
  `0x800`。
- `test_process` 的合法备用栈改为 `0x81006400 + 0x400`；非对齐、太小、
  越界和栈顶以上四组非法地址同步上移。`exec` 仍只把正文装进代码第一页，
  本任务没有扩大 `FEXE` 载荷。

验收：

- `make all` 通过；`make test` 三组 OK：

```text
fortuna process tests: OK
fortuna fd tests: OK
fortuna vfs tests: OK
```

- `exec /faulttest` 在新布局下：

```text
faulttest: start
Fortuna user page fault: scause=13 code=13 stval=2164289536 sepc=2164261200 pid=2 tid=2
faulttest: default sig 11 PASS
Fortuna user page fault: scause=13 code=13 stval=2164281344 sepc=2164261442 pid=3 tid=2
faulttest: guard sig 11 PASS
Fortuna user page fault: scause=13 code=13 stval=2164289536 sepc=2164261780 pid=4 tid=2
faulttest: handler
faulttest: handler code 77 PASS
faulttest: PASS
```

  `2164289536=0x81007000` 是栈顶以上，`2164281344=0x81005000` 是 guard；
  第三段注册 `SIGSEGV` handler 后仍退出 77。连续三次运行 `/faulttest` 均 PASS。
- 回归：`/altstacktest`、`/sigtest`、`/stopconttest`、`/jobctltest`、
  `/ttictest` 全部 PASS；`/ttictest` 的 TTIN/TTOU/TSTP 三段均通过。
- 构建尺寸：`kernel.elf` 114,104 B；`llvm-size` text 60,116 / data 26,684 /
  bss 614,368 / dec 701,168；BSS 比 F003.25 增加 65,536 B（每槽代码多
  4 KiB × 16 槽）。`.user` 仍为 16,336 B，五页 20,480 B 余 4,144 B；
  `faulttest.bin` 1,567 B，`altstacktest.bin` 844 B。

说明：验证中曾出现一次 `faulttest: FAIL handler code`；重新 `make all` 链接后
连续三次通过，期间没有为 handler 路径改代码，之后未再复现。

边界：代码页仍是按进程槽静态分配的固定五页，不是按需分页或 ELF 段映射；
`exec` 仍只支持不超过 4 KiB 的 `FEXE` 正文，只写代码第一页。guard 只覆盖
代码与栈之间一页，不是完整地址空间隔离。仍没有 shell `jobs/fg/bg` 作业表、
`tcsetpgrp` 后台调用检查、`wait` 的 STOPPED/CONTINUED 状态和孤儿组规则
（F003.27 已补前两项和 wait 事件，仍无孤儿组规则）。

提交：`762cc2e feat(fortuna): 用户代码段扩到五页`。本地提交，不 push。

## F003.27 shell 作业表与 fg/bg 作业控制

动机：F003.25 已能让后台进程组在读写 TTY 时停住，但 shell 看不到停止事件，
也没有作业身份，无法把作业重新切回前台或恢复。F003.26 把用户代码扩到五页，
为作业表腾出空间；F003.27 把 wait 事件、`tcsetpgrp` 后台检查和 shell 作业表
一起接通。

实现：

- `process.h` 增加 `FORTUNA_WAIT_WUNTRACED=1u`、
  `FORTUNA_WAIT_WCONTINUED=2u`、`FORTUNA_WAIT_STOP_CODE(sig)=0x40000000|sig`
  和 `FORTUNA_WAIT_CONTINUED_CODE=0x20000000`；`struct process` 增加
  `u8 stop_sig`、`u8 continued`，在 `process_clear()`/`process_alloc()` 清零。
- `sched_stop_process()` 首次停住时记录 `stop_sig = last_sig`，清
  `continued`；`sched_continue_process()` 清 `stop_sig`、置 `continued=1` 后
  放回 READY。
- `SYS_WAIT(a0=pid, a1=code, a2=options)` 只接受 0/`WUNTRACED`/
  `WCONTINUED`/两者组合，其他位返回 -1。`child_find()` 先找未报告的
  continued，再找 stopped；stopped 要求 `stop_sig!=0`。wait 取走事件后清
  对应标志，避免重复上报。
- `kill_deliver()` 对默认动作的 `SIGTSTP/SIGTTIN/SIGTTOU` 和 `SIGSTOP` 在
  发送点直接 `sched_stop_process()`，并清该信号 pending；自定义 handler 和
  `SIG_IGN` 不直接停。这样避免“sleep 被连续 -3 唤醒但停止信号没赶上投递”
  导致作业直接跑完退出。
- `sys_tcsetpgrp()` 先查 TTY、目标组同会话且非 0；调用者组不在前台、SIGTTOU
  既未 `SIG_IGN` 也未屏蔽时，向调用者投 `SIGTTOU` 并返回 -3；否则改
  `console_fg_pgrp`，成功 0，其他失败 -1。
- `user/lib.h` 增加 `WAIT_WUNTRACED/WAIT_WCONTINUED`、
  `WAIT_STOP_CODE/WAIT_CONTINUED_CODE`、`WAIT_IS_STOPPED/WAIT_IS_CONTINUED`
  和 `user_wait_options(pid, code, options)`。
- `shell.c` 在 `user_main` 栈上放 `struct shell_job jobs[4]`（用户代码页只读，
  不能放可写全局），状态 free/running/stopped，只存 pid/pgid/state。
  shell 启动时把 SIGTTOU/SIGTTIN/SIGTSTP 设为 `SIG_IGN` 并
  `tcsetpgrp(0, 自己组)`；`spawn` 的 child 恢复三个信号默认动作、
  `setpgid(0,0)`，父 `setpgid(pid,pid)` 后登记作业，输出
  `spawn: pid N job M`。child 用 `for(i=0;i<120;i++) user_sleep(10);` 约
  12 秒，避免单次长睡眠被 SIGCONT 提前唤醒后直接退出。
- `jobs` 逐槽用 `SYS_PROC_STATE` 更新：线程消失释放槽，PSTATE=5
  （ZOMBIE）`wait` 回收并释放，PSTATE=6 标 stopped，其余 running；打印
  `<job> pid <pid> running` / `<job> stopped` / `jobs: none`。
- `fg <job>` 切前台，stopped 作业向 `-pgid` 发 SIGCONT，再
  `wait(WUNTRACED)`；恢复 shell 组，`WAIT_IS_STOPPED` 保留作业并打印
  `fg: stopped`，否则释放并打印 `fg: done`。`bg <job>` 对 stopped 作业发
  SIGCONT 并标 running，打印 `bg: resumed`；running 打印 `bg: running`。
- `jobctltest.c` 合并两条后台 `tcsetpgrp` 用例：未屏蔽 SIGTTOU 时 child
  被停住、前台组不变、SIGKILL 后 wait 得 `0x80000009`；屏蔽 TTOU 时切组
  成功、父进程读回确认、child 正常退出。最初拆成两个函数时镜像 4,218 B，
  超过 `SYS_EXEC` 的 4 KiB FEXE 正文上限，QEMU 报
  `exec: failed: /jobctltest`；合并后 3,653 B 恢复。
- `stopconttest.c` 的 child 改为无限 `sleep(10)`，避免 stop/continue 与退出
  竞态；新增 `WUNTRACED` 校验 `WAIT_STOP_CODE(SIGSTOP)`，SIGCONT 后
  `WCONTINUED` 校验 `WAIT_CONTINUED_CODE`。`ttictest.c` 的 TTIN/TTOU child
  显式恢复 `SIG_DFL`，因为父测试进程可能继承 shell 的 `SIG_IGN`。

验收：

`make -B all` 通过；直接 `make all` 曾报 `Nothing to be done`，所以强制重建。
`make test` 输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
fortuna vfs tests: OK
```

`/jobctltest`：

```text
jobctltest: start
jobctltest: query PASS
jobctltest: child foreground PASS
jobctltest: bg SIGTTOU PASS
jobctltest: bg blocked PASS
jobctltest: session PASS
jobctltest: finish PASS
```

`/stopconttest`：stopped PASS、wait stopped PASS、wait cont PASS、child SIGCONT
handler、cont PASS、kill stopped PASS、PASS。
`/ttictest`：TTIN PASS、TTOU PASS、TSTP PASS、PASS。
`/sigtest`：ignore/blocked/pending/mask/handler 1 queued/handler 2/PASS calls 2
pending 0/SIGCHLD PASS。
`/faulttest`：default sig 11、guard sig 11、handler code 77、PASS。
`/altstacktest`：config/alt/fallback/PASS。
`/pgrptest`：group IDs/group stop/group cont/session isolation/group kill/PASS。

shell 实跑：`spawn` 得 `spawn: pid 2 job 1`；`jobs` 得
`1 pid 2 running`；`kill 2 19` 后 `jobs` 得 `1 stopped`；`bg 1` 得
`bg: resumed`，`jobs` 回到 running，约 12 秒后 `jobs: none`。
`spawn` + `kill 2 19` + `fg 1` 得 `fg: done`，再 `jobs` 得
`jobs: none`。连续 4 次 `spawn` 后第 5 次报
`spawn: job table full`。非法 `bg 1`/`fg 9` 报
`bg: usage: <job>`/`fg: usage: <job>`。`echo pipeok | sink` 输出
`pipeok`、`pipe: pid 2 code 0`，管道未回归。

说明：`fg` 的 `WAIT_IS_STOPPED` 分支没有被 shell 实跑观察到；实际只验证
“stopped 作业 fg 后 SIGCONT、继续运行到退出并收回终端”。wait 的 STOPPED
返回码由 `/stopconttest` 和 `/jobctltest` 验证。

尺寸：`kernel.elf` 119,160 B；`llvm-size` text 63,132 / data 28,264 /
bss 614,432 / dec 705,828 / hex ac524。`.user` 从 F003.26 的 16,336 B 增至
19,040 B，位于 `0x81000000..0x81004a5f`；五页 20,480 B，余 1,440 B。
`jobctltest.bin` 3,653 B，`stopconttest.bin` 1,793 B。`.user_guard` 仍
`0x81005000`，`.user_stack` 仍 `0x81006000`。

边界：作业表固定 4 槽，只存 pid/pgid/状态，不保存命令行，没有 `%+`/`%-`；
没有 stopped 作业超时清理。`wait` 只有 stop/continue 单标志而不是事件队列，
未报告的 stop 会被后续 SIGCONT 清掉。没有终端行规程，Ctrl-Z 不会自动向前台
组发 SIGTSTP。`tcsetpgrp` 不自动回收前台组，孤儿组规则和 `TIOCSCTTY` 未实现。
多段管道、引号/转义、并发命令组仍未实现；`exec` 仍只装代码第一页，FEXE
正文 ≤4 KiB。COW、按需分页、用户堆增长、ELF/argv/envp、嵌套目录、fsck、
块位图、多核和网络均未实现。

提交：`c32c73e feat(fortuna): 增加 shell 作业表与 fg/bg 控制`。9 个文件，
525 insertions / 36 deletions；本地提交，不 push。

## F003.28 虚拟内存与分片机

术语先定死，两个词指两件事：

- 虚拟内存：许给分片机的一片广阔地址空间，只记账不占物理。
- 分片机：一片隔离出来的实际内存空间。一台分片机一份 Sv32 页表、一片虚拟
  内存，物理页向分片机存储按片领取。

动机：F003.27 之前，用户地址空间和物理内存是同一件事——页表里没有的地址就是
错的地址，能用的上限等于静态分给它的几页。虚拟内存把“空间”和“落地”拆开。

做法：

- 虚拟内存表：`struct vm_area[4]`，每项只存 base/size/prot。
  `vm_space_create_image` 末尾默认许下 `0x81008000`–`0x82000000` 共 15.9 MiB，
  页表不动。
- 分片机存储：`frame_pool[512][4096]` 加 16 字位图，共 2 MiB，全局共享。
  `frame_alloc` 清零后交付，`frame_free` 只回收存储内地址。
- `vm_fault(space, va, write)`：查虚拟内存表 → 命中则取片、写 PTE
  （`PTE_U_RW`）、`sfence.vma`、返回 0。调用点在 `trap.c` 的
  `handle_user_page_fault`，成功时打印前四次 `vm: shard n/512 at 0x…` 后直接
  return，`sepc` 不动。
- 页表从每台分片机 1 张 L2 扩到 4 张，对应 4 个 4 MiB 窗口；`struct vm_space`
  的 `l1_pa` 改为数组，`build_root()` 建 4 个窗口项。
- `vm_space_clone` 复制父机存储内有效片：逐片 `frame_alloc` + `memcopy`，
  权限位照抄，存储不足则 `vm_space_free(dst)` 回滚并返回 -1。
- `vm_init` / `build_root` 的内核映射从 1 个大页扩到 4 个（16 MiB）。

接入时踩到的真实故障：分片机存储 2 MiB 加每台分片机的静态页后，BSS 到
`0x80620560`，内核页表只映第一个 4 MiB 大页，访问存储尾部落进没有处理器的
S-mode 缺页，现象是 `shell ready` 之后完全静默、没有 fault 打印。扩到 4 个大页
后恢复。

验收：

启动行 `vm: 15 MiB promised per shard, storage 512 x 4 KiB`。

`/vmtest`（新）：`start` → `promised low ok` → `window cross ok` →
`last page ok` → `fork copy isolated ok` → `pool exhausted sig 11 PASS` →
`outside sig 11 PASS` → `PASS`。对应 `vm: shard 1/512 at 0x81100000`、
`shard 2/512 at 0x81400000`、`shard 3/512 at 0x81fff000`；存储耗尽测试先
`vmtest: 400 pages ok`（1.6 MiB 兑现成功），再写第 513 页起收到 SIGSEGV。

回归：`/faulttest` default sig 11 / guard sig 11 / handler code 77 / PASS；
`/sigtest` 全部段落到 `SIGCHLD PASS calls 1`；`/pipetest` 到 `default`；
shell 逐字符输入与 `exec` 正常，`fortuna>` 回显正常。

尺寸：`kernel.elf` 680,604 B；`llvm-size` text 179,936 / data 424,296 /
bss 3,745,120 / dec 4,349,352 / hex 425da8。`.user` 14,880 B，位于
`0x81000000..0x81003a1f`；六页 24,576 B，余 9,696 B。

边界：无 swap、无 COW、无 `mmap`/`munmap`；虚拟内存只在创建分片机时由内核
许下，U-mode 不能自己许；每台分片机最多 4 段；存储全局共享、不按分片机限额、
不做回收，存储空了直接 SIGSEGV。`fork` 复制是同步全量复制，不是写时复制。

提交：`feat(fortuna): 增加虚拟内存与分片机`。8 个文件（`vm.h`、`vm.c`、
`trap.c`、`main.c`、`ramfs.c`、`Makefile`、`user/vmtest.c`、`user/faulttest.c`），
本地提交，不 push。


## F003.29 行为本能：避障

动机：行为层原先把避障写成"正前 0.30 m 以内油门清零"，方向仍由目标给。车头
照旧指着石头，结果是停在前面顶着，而不是绕开。要的是本能：看见就提前让，让
不过去才退。

做法（`common/skill`）：

- 三段扇区取最近表面距离：正前 ±15°（`SKILL_CONE_N` 63305）、两侧
  15°–75°（`SKILL_CONE_S` 16962），各自维护最近 `surf` 与方位余弦。
- 危险度从 `AVOID_WARN` 3.0 m 到 `SKILL_FAR` 1.0 m 线性升到 1；转向量
  `侧别 × 0.70 × 危险度 × gain × cos`。
- 缝隙优先：`nf >= nl && nf >= nr` 时 `side = 0`，按 `(nr - nl) / (nl + nr)`
  微调居中；穿缝状态持续到退出 3.0 m。
- 侧别锁定：`hold` 锁 3 拍；只在 `side == 0` 时重新选；贴进 `AVOID_STOP`
  0.55 m 连续 20 拍才满舵后退。
- 油门 `0.55 + 0.45 × (1 - 危险度)`；正前 0.55 m 内转 `AVOID_BACK` -0.5。
- `struct skill_avoid { hold, stuck, hard, calm, side, gain, last }` 跟着
  `struct skill_out` 的 `gain` 一起发出，调用方不必自己记状态。

接入时踩到的三个真实故障：

1. `SKILL_FAR`（1.0 m）被当作三段扫描的"无穷远"初值。它比 1.2 m 的警戒线
   还小，"没有障碍"被读成"1 m 处有障碍"，车一路躲空气。改成独立哨兵
   `SKILL_NONE`（100 m），`out->front` 单独判，不拿它做除法。
2. 转向给满太晚。0.70 舵对应转弯半径约 1.9 m，横向错开一米要先前进两米；等到
   0.55 m 才满舵，几何上已经转不过来，head-on 撞 12 次。把转向起点提到 3.0 m，
   并乘方位余弦，车不再绕着石头画圈。
3. 正前扇区 ±25° 把分列 ±18° 的两块石头合并成一个"正前近障"，缝隙判据永远
   不成立，窄口被当成堵墙。正前收到 ±15° 后两侧各归各，缝隙才判得出来。

另外两处是测试自己的错，不是实现的错：1.0 m 窄口的石头摆在 ±0.5、半径 0.25，
实际缝隙只有 0.5 m，比车窄一半，是墙不是口，改成 ±1.0（缝隙 1.5 m）；场景
跑到 160 拍时车已到点并冲过 0.2 m，之后满舵掉头回去的返航振荡被算成"在口上
抖动"，改为到点即停。

验收：`tools/drive/avoidtest.c` 四场景，自带物理积分，不接核。

- 正前单石：最近表面 0.68 m，接触 0 次，终点 `(2.81, 9.44)`。
- 左前斜石：最大方向 1.00，接触 0 次。
- 1.5 m 窄口：接触 0 次，方向翻转 0 次，终点 `(0.00, 6.88)`。
- 习惯化：30 拍危情后 gain 0.35，安静 20 拍回到 1.00。

内核侧回归：`make -j4` 通过，`kernel.elf` 684,836 B；`llvm-size` text 181,326 /
data 424,296 / bss 3,745,120。QEMU 跑 `/vmtest` 五项全 PASS（`promised low ok`、
`window cross ok`、`last page ok`、`fork copy isolated ok`、`pool exhausted sig 11`、
`outside sig 11`），`/faulttest` 四项全 PASS，启动行仍是
`vm: 15 MiB promised per shard, storage 512 x 4 KiB`。

`driver.exe` 重建后跑 1800 拍：经过 `(-8, 2)` 与 `(-3, -3)` 两块石头，最近
表面间隙 0.53 m 与 0.49 m，都大于车半径 0.42 m；`blocked` 列全程 0。

host 回归：`test_memoria` 全部通过，`FAIL` 计数 0。

边界：只做近距反应，不预测运动障碍，不做全局路径规划；扇区之外不看；卡住
判据用距离不用速度。参数（3.0 m 起点、0.70 舵、0.55 油门下限、20 拍脱困）是
按 `driver` 的车体尺寸（轴距 0.572 m、`STEER_MAX` 0.45）拍的，换车要重标。

提交：`feat(skill): 增加避障本能`。7 个文件（`skill.h`、`skill.c`、`driver.c`、
`avoidtest.c`、`test_memoria.c`、`docs/fortuna/design.md`、
`docs/kernel/fortuna-tasks.md`），本地提交，不 push。


## F003.30 行为核转正：后台进程与自己的分片机

`memoria` 之前是一个内核线程：有自己的栈、自己的睡眠、自己在就绪队列里的位置，
却没有进程身份。它在 `ps` 里查不到，`fork` 不到，162 KiB 的权重体躺在内核 BSS 里。
这套待遇是进程才该有的，而它干的是内核的一步计算。位置不对，观感就不对。

改成正经的后台进程，不改调度语义：

- `process_alloc` 给它一个进程位，`vm_space_create_image(&vm, slot, 0, 0)` 建一台
  空的分片机（没有用户镜像，代码仍在内核里），priority 8 进 fair 列。
- `process_bind_thread` 之外还要补一句 `t->process = p`：调度器靠 `thread->process`
  才知道该切哪台分片机。漏这句时进程明明建好了，线程却一直在内核 satp 下跑，
  462 KiB 写进内核直映的那 4 MiB 窗口，看起来一切正常，实际分片机一个片都没用。
- 权重体改成指针。编译时给 `MEM_W_DYNAMIC`，`mem_w_store` 不再进 BSS，只剩
  一个指针，由 `mem_attach((void *)VM_HEAP_BASE, VM_HEAP_SIZE)` 指到自己的堆首。
  第一次 `mem_init` 的 memset 就地触发缺页，113 片按需领完。
- `trap.c` 里 `sstatus.SPP = 1` 的缺页不再一律 panic：地址落在当前进程的许诺
  区里就兑一片、不推进 `sepc`、重执那条指令，落空才 panic。取指错误不兑现。

存储从 `frame_pool[512][4096]`（2 MiB）扩到 `[1024][4096]`（4 MiB）：113 片常驻
行为核之后，池子只剩 399 片，`/vmtest` 的 400 页连吃测试会正好撞上。
overcommit 从 8 倍降到 4 倍。

`/vmtest` 的连吃上限从 600 页改到 1400 页，否则吃不穿变大的池子，
“碰空必须是 SIGSEGV”那条断言会静默失效。

验收：

- `make -j4` 通过，`kernel.elf` 684,904 B，`llvm-size` text 181,630 / data 424,296 /
  bss 5,380,160（较之前 3,745,120 涨的是存储那 2 MiB，减掉的是搬走的 462 KiB）。
- 启动行 `vm: 15 MiB promised per shard, storage 1024 x 4 KiB`。
- `memoria: task 1 pid=2 shard=1`，随后 `vm: shard 1/1024 at 0x81008000 kernel`、
  `shard 2/1024 at 0x81009000 kernel` —— 内核态缺页真的在兑。
- `ps` 里 `2 3 8 BLOCKED BLOCKED`，跟 shell 同列，状态和 block 计数都在。
- `/vmtest` 六项全 PASS（`400 pages ok` 之后 `pool exhausted sig 11 PASS`）。
- `make test` 全过，`test_sched_policy` 与 `test_memoria` 无回归。

边界：行为核仍然跑 S 模式，不收信号、不可 `fork`、没有 argv；`kill 2` 能把信号
挂进 pending，但 S 模式线程永远不会回 U 模式收它，这条语义是空的，写在这里
而不假装它有。它也不会 `exit`——常驻是它的设计，不是没实现。

提交：`feat(memoria): 行为核转为后台进程，权重体住进分片机`。

## 空白清单

这份清单记的是「看着有、其实空」的位置：代码里有路径，跑起来不生效，或者能力在
`common/` 里完整、内核里没有接线柱。每一条都给了能查证的符号，不写印象。

### 一、曾经验收过、现在断线的

`cognition.c` 是 M1–M5 的内核侧载体，`671d21a8` 换成 `memoria_task.c` 之后没有搬过来。
common 里的实现都还在，内核里一次调用都没有。历史提交：`4527ba33`（内置）、
`704902a5`（可塑与快照）、`eec2add1`（unit 生长）、`665f2165`（hidden 加宽）、
`03e3b682`（NPC）、`1d7ecf09`（语音）。

1. **权重快照与回滚**。`mem_checkpoint()` / `mem_restore()` 在
   `common/memoria/memoria.c` 里完整，内核里只调了 `mem_checkpoint_bytes()`
   打印一个 465260B，从没落过盘，也没有回滚入口。M2.5 说的「快照与异常留痕」
   在内核侧是空的。
2. **unit 生长**。`mem_grow_unit()` 零调用，`syscall.h` 里连编号都撤了。
   `units` 永远停在 1/3。
3. **hidden 加宽**。`mem_widen_hidden()` 同上，`hid` 永远 32/64。
4. **NPC 行为层**。`mem_npc.c` / `mem_npc.h` 完整，内核零调用。
5. **语音**。`mem_voice.c` 完整，内核零调用。`a2dp.c` 的出声路径还在，
   但没有人往里送句子——M5 的耳机逐句说话现在只有代码，没有触发点。

### 二、行为核自己的语义空洞

6. `kill 2` 能把信号挂进 pending，但行为核跑 S 模式，永不回 U 模式，
   `deliver_signals` 只在 U 模式返回路径上被调用，所以这条信号永远收不到。
7. 不可 `fork`、无 argv/envp、不会 `exit`。常驻是设计，不是缺实现。
8. `SIGSTOP` 能把线程置 STOPPED，但停住之后没有恢复入口，也没有作业控制
   能看到它。

### 三、分片机与存储的边界

9. **片在僵尸期仍然占着**。进程 `exit` 后变 ZOMBIE，它的分片机要等父进程
   `wait` 走 `child_reap()` 才整台还回位图；`child_reap()` 先 `vm_space_free()`
   再 `process_release()`，顺序是对的。没人 `wait` 的僵尸一直占着片——这是
   fork/wait 语义，不算漏，但排查存储不够时先看 `ps` 里的 ZOMBIE。
10. **无 swap、无 COW、无 `mmap`/`munmap`**。存满就是满，`frame_alloc` 返回
    非零，缺页路径 panic 或投 SIGSEGV。
11. **每台分片机最多 4 段 `vm_area`**（`VM_AREA_MAX`），只认 `VM_PROT_WRITE`；
    `VM_PROT_READ` 不参与判断，新兑现的页一律 `PTE_U_RW`，所以没有只读页、
    没有可执行位，W^X 不成立。
12. **4 倍 overcommit 是承诺，不是限额**。`VM_HEAP_END` 到 15.9 MiB，存储
    4 MiB，谁都能吃光，没有按进程或按分片机的配额。做限额要一块每分片机的
    计数位图，现在没有。
13. **存储不按分片机配额**。`frame_pool` 是全局位图，先到先得。
14. `vm_space_free()` 会遍历 L1 把片还回位图，幂等，已核。

### 四、内核其余未做项

15. 终端行规程 Ctrl-Z、完整 POSIX 作业控制、孤儿组规则、`tcsetpgrp` 自动回收。
16. 多段管道、引号/转义、并发命令组；shell 先要减体积。
17. ELF 加载 argv/envp（`exec` 现在只接受内嵌 blob 加固定参数）。
18. FortunaFS 的块位图、fsck、根目录 inode 回收。
19. **`RT_BG_TASKS` 默认 0**，`rt_platform.c` 里那个制造 CPU 负载的
    `rt_bg_thread` 从未启用。RT 跑分测的是空载抖动，不是满载。

### 五、机器侧（`tools/machine`，不是内核）

20. 窗口固定 110×30，不支持缩放重排；改尺寸要重算 `g_cw`/`g_lh` 和字符网格。
21. 不提供 virtio-blk 与 virtio-net，内核驱动干净失败。想看块设备要另一条路。
