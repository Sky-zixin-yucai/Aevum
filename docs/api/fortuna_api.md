# Fortuna API

Fortuna 目前没有 HTTP API。syscall ABI 是 P2.2.2 的试验契约；shell 在 U-mode，
`SYS_EXEC` 能从 VFS 装入第二个 U-mode 程序。P4.1 另有内部 virtio-blk
块设备接口，P4.2 增加 FortunaFS 读，P4.3 增加单扇区写、块缓存和
`SYS_VFS_WRITE` 覆盖写，P4.4 增加 `SYS_VFS_CREATE/APPEND/TRUNCATE` 和
FortunaFS 的 inode/目录回写，P5.0 增加 fd ABI，F002.1 把 fd 表挂进进程并
增加 `SYS_GETPID/SYS_THREAD_PID`，F002.2 同步进程状态并增加
`SYS_PROC_STATE/SYS_PROC_BLOCKS`。

## 调度接口

定义在 `src/kernel/fortuna/sched.h`。

| 函数 | 作用 |
| --- | --- |
| `sched_init()` | 清空线程表，建立 idle，当前线程设为 boot |
| `thread_create(fn, arg, priority)` | 建立静态栈上的内核线程，返回指针或 `0` |
| `thread_create_user(entry, stack_top, priority, process)` | 建立 U-mode 线程并绑定进程；`process` 必须非空 |
| `thread_yield()` | 主动让出 CPU |
| `thread_sleep(ticks)` | 阻塞指定定时 tick |
| `thread_exit()` | 当前线程转 ZOMBIE，不再返回 |
| `sched_exit_current()` | trap 内把当前线程置 ZOMBIE 并请求重调度 |
| `sched_tick()` | 定时器 tick，推进时钟并唤醒到期线程 |
| `sched_on_trap(frame)` | trap 返回前决定是否换 frame |
| `sched_ticks()` | 返回累计 10 ms tick |
| `sched_thread_capacity()` | 返回静态线程槽数量 |
| `sched_thread_info(i, &prio, &state)` | 读取槽的优先级和状态；未使用返回 0 |
| `sched_thread_pid(i)` | 返回线程槽绑定的 PID；idle/未绑定返回 0 |
| `sched_thread_proc_state(i)` | 返回线程槽绑定进程的状态；无进程返回 `PROCESS_UNUSED` |
| `sched_thread_proc_blocks(i)` | 返回进程进入 BLOCKED 的累计次数；无进程返回 0 |
| `sched_state_name(state)` | 返回状态名 |

优先级范围 0..31，数值越大越高；idle 固定 0。线程状态是
`UNUSED / READY / RUNNING / BLOCKED / ZOMBIE`。

`thread_sleep/yield` 在 `wait_interrupt()` 中重新打开 `sstatus.SIE`；
这是阻塞 syscall 能从 trap 内被唤醒的必要条件。

## Sv32 接口

定义在 `src/kernel/fortuna/vm.h`：

- `vm_init()`：建根页表和用户二级表；用户代码两页 `0x81000000..0x81001fff`，
  用户栈一页 `0x81002000..0x81002fff`。
- `vm_enable()`：写 `satp`、`sfence.vma`，并设置 `sstatus.SUM`。
- `vm_user_code_writable()`：把第一页代码临时改成 U|RW。
- `vm_user_code_executable()`：把第一页代码改回 U|RX，执行 `sfence.vma` 和 `fence.i`。

当前映射固定在 `vm.c`，没有 `vm_map()`、`vm_unmap()` 和页错误处理。

## syscall ABI

| 号 | 名称 | 参数 | 返回 |
| --- | --- | --- | --- |
| 1 | `SYS_WRITE` | `a0=用户缓冲区`，`a1=长度` | 写入字节数 |
| 2 | `SYS_EXIT` | 无 | 不返回 |
| 3 | `SYS_READ` | `a0=用户缓冲区`，`a1=容量` | 行长度；Ctrl-C 返回 -1 |
| 4 | `SYS_VFS_COUNT` | 无 | 节点槽数 |
| 5 | `SYS_VFS_INFO` | `a0=槽`，`a1=名字缓冲`，`a2=容量` | 文件大小；失败 -1 |
| 6 | `SYS_VFS_OPEN` | `a0=路径` | 节点槽；失败 -1 |
| 7 | `SYS_VFS_READ` | `a0=槽`，`a1=offset`，`a2=缓冲`，`a3=容量` | 读取字节数 |
| 8 | `SYS_TICKS` | 无 | 10 ms tick |
| 9 | `SYS_THREAD_COUNT` | 无 | 线程槽数 |
| 10 | `SYS_THREAD_STAT` | `a0=槽` | `prio << 8 \| state`；未用 -1 |
| 11 | `SYS_EXEC` | `a0=路径` | 成功不返回；失败 -1 |
| 12 | `SYS_VFS_WRITE` | `a0=槽`，`a1=offset`，`a2=缓冲`，`a3=长度` | 写入字节数；只读/越界 -1 |
| 13 | `SYS_BLOCK_STAT` | `a0=0 命中 / 1 缺失 / 2 写穿` | 计数；其他 -1 |
| 14 | `SYS_VFS_CREATE` | `a0=路径` | 0/-1 |
| 15 | `SYS_VFS_APPEND` | `a0=槽`，`a1=缓冲`，`a2=长度` | 追加字节数；只读/满 -1 |
| 16 | `SYS_VFS_TRUNCATE` | `a0=槽`，`a1=新大小` | 0/-1；只允许收缩 |
| 17 | `SYS_OPEN` | `a0=路径`，`a1=flags` | fd；失败 -1 |
| 18 | `SYS_CLOSE` | `a0=fd` | 0/-1 |
| 19 | `SYS_FD_READ` | `a0=fd`，`a1=缓冲`，`a2=长度` | 读取字节数；失败 -1 |
| 20 | `SYS_FD_WRITE` | `a0=fd`，`a1=缓冲`，`a2=长度` | 写入字节数；失败 -1 |
| 21 | `SYS_FD_SEEK` | `a0=fd`，`a1=offset` | 0/-1；不能越过文件大小 |
| 22 | `SYS_GETPID` | 无 | 当前进程 PID；无进程 -1 |
| 23 | `SYS_THREAD_PID` | `a0=线程槽` | 绑定 PID；idle/无效槽 0 |
| 24 | `SYS_PROC_STATE` | `a0=线程槽` | 进程状态；无进程 0 |
| 25 | `SYS_PROC_BLOCKS` | `a0=线程槽` | 进入 BLOCKED 的累计次数 |

`a7` 是调用号；`ecall` 后 `sepc += 4`。用户指针只允许
`0x81000000..0x81002fff`。`SYS_READ` 目前用 10 ms 轮询，不是等待队列。
`SYS_VFS_READ` 的 `a1` 是文件偏移，shell 用 `syscall4` 循环读到 EOF。
`SYS_VFS_WRITE` 只覆盖已有文件大小内的字节，`a1 + a3` 不能超过文件大小；
它不改变 inode 的 size/blocks。`SYS_BLOCK_STAT` 用于 `cache` 命令。
`SYS_VFS_CREATE` 只接受 `/disk/<name>` 或 `disk/<name>`，名字不能含 `/`；
路径受 `VFS_NAME_MAX=24` 限制，`/disk/<name>` 最多 24 个字符（带前导斜杠时
name 最多 18 个字符）。
`SYS_VFS_APPEND` 从当前 node size 追加，单文件上限 2048 B；
`SYS_VFS_TRUNCATE` 只允许把文件缩短到新大小，不能扩大。

`SYS_OPEN` 的 flags 是 `0=FD_RDONLY`、`1=FD_WRONLY`、`2=FD_RDWR`。每个进程有
固定 8 槽 fd 表，`0/1/2` 在进程分配时预置为 TTY stdin/stdout/stderr；打开成功
返回最小空槽，失败 -1。`SYS_FD_READ/WRITE` 用 fd 自己的 offset，成功返回字节数，
越界/权限不符返回 -1；`SYS_FD_SEEK` 只允许 `offset <= 文件大小`。`SYS_CLOSE` 关闭后，
重复关闭和继续读写都返回 -1。fd 表取自 `process_current()->fds`，没有当前进程
时这些调用返回 -1。

`SYS_GETPID` 返回当前进程 PID；`SYS_THREAD_PID` 返回线程槽绑定的 PID，
idle 线程没有进程返回 0。`SYS_PROC_STATE` 返回绑定进程的状态，
`SYS_PROC_BLOCKS` 返回进入 BLOCKED 的累计次数；两者对 idle/无效槽返回 0。
TTY 轮询每 10 ms 阻塞一次，所以 `SYS_PROC_BLOCKS` 统计的是 sleep 次数。

`SYS_EXEC` 只接受 `FEXE` 头 + 平铺 RV32 正文，正文最多 4092 字节；
入口是 `0x81000004`。它清空代码页、写入正文、切换 PTE 权限、清零 trap frame，
然后返回用户态。成功 exec 不返回；路径不存在、文件太大或缺 `FEXE` 头返回 -1。
没有 argv/envp，也没有 ELF 解析。

## 用户库

`src/kernel/fortuna/user/lib.h` 是 header-only 用户库，不链接 libc：

- `syscall3(a7, a0, a1, a2)` / `syscall4(a7, a0, a1, a2, a3)`：`ecall` 包装。
- `user_write/user_puts/user_read/user_exit/user_exec/user_vfs_write/user_block_stat/
  user_vfs_create/user_vfs_append/user_vfs_truncate`：最小包装。
- `user_open/user_close/user_fd_read/user_fd_write/user_fd_seek`：P5.0 fd 包装。
- `user_getpid/user_thread_pid/user_proc_state/user_proc_blocks`：F002.1/F002.2 PID
  与进程状态包装。
- `SYS_WRITE..SYS_PROC_BLOCKS` 常量；`FD_RDONLY/FD_WRONLY/FD_RDWR` flags。

shell 和 `user/exec.c` 都只用这一个头，不依赖内核内部头文件。

## TTY 接口

定义在 `src/kernel/fortuna/tty.h`：

- `tty_init()`：清编辑行、输入队列和中断标志。
- `tty_input(c)`：UART IRQ 调用；处理回显、退格、Ctrl-C、回车入队。
- `tty_read_line(buf, cap)`：`SYS_READ` 调用；返回行长度，Ctrl-C 返回 `-1`。
  队列空时 `thread_sleep(1)`。

TTY 只有 canonical 行输入，没有 raw 模式、终端属性和信号生成。

## VFS/ramfs/FortunaFS 接口

定义在 `src/kernel/fortuna/vfs.h`：

- `vfs_init()`：清空 12 个静态节点。
- `vfs_register(name, data, size)`：注册一个 ramfs 平铺节点；去前导 `/`，
  拒绝重名、超长和表满。
- `vfs_register_file(name, size, inode, read, write, truncate)`：注册磁盘节点，
  `read/write` 都是 `(inode, offset, buf, len)` 回调，`truncate` 是
  `(inode, size)`；`write`/`truncate` 可为 0。
- `vfs_lookup(path)`：精确查找，返回节点或 `0`；`/motd` 和 `motd` 等价。
- `vfs_at(index)`：按槽取已用节点；`vfs_capacity()` 返回 12；
  `vfs_has_free_slot()` 供创建前检查是否有空槽。
- `vfs_read_node(node, offset, buf, len)`：统一按 offset 读取；ramfs 复制
  `.rodata`，磁盘节点调用回调。返回字节数或负错误。
- `vfs_write_node(node, offset, buf, len)`：先检查 `offset <= size` 且
  `len <= size-offset`，再调写回调；ramfs 无回调返回 -1。
- `vfs_append_node(node, buf, len)`：以 `node->size` 为 offset 调写回调；
  `vfs_truncate_node(node, size)`：只允许收缩；两者成功后由 syscall 调
  `vfs_set_size()`。
- `vfs_set_size(index, size)`：只更新带写回调的节点 size。

`struct vfs_node` 有 `name/data/size/inode/read/write/truncate/used`；没有
目录对象、权限和动态 inode。`ramfs_init()` 注册 `/motd`、`/README`、
`/hello.txt`、`/exec`。`fortunafs_mount("disk")` 把 FFS 根目录条目注册成
`/disk/<name>`；`SYS_VFS_CREATE` 成功后追加注册新节点。

## fd 接口

定义在 `src/kernel/fortuna/fd.h`：

- `fd_table_init(table)`：清空 8 槽，预置 `0=stdin`、`1=stdout`、`2=stderr` 三个 TTY fd。
- `fd_open(table, path, flags)`：查 VFS 节点，分配最小空槽；RDONLY/WRONLY/RDWR
  分别设置 readable/writable，带写权限时节点必须有写回调。
- `fd_read(table, fd, buf, len)` / `fd_write(table, fd, buf, len)`：检查权限后读写，
  并推进 fd 的 offset；TTY fd 走 `tty_read_line` / `uart_putc`。
- `fd_seek(table, fd, offset)`：只允许 VFS fd 且 `offset <= node->size`。
- `fd_close(table, fd)`：释放槽；重复关闭或关闭后读写返回 -1。

`struct fd_entry` 保存 `node/offset/used/type/readable/writable`，进程持有
`struct fd_table { struct fd_entry entries[FD_MAX]; }`。没有引用计数和
`O_APPEND/O_CREAT/O_TRUNC`；每进程独立，当前只有 PID 1 一个用户进程。

## FortunaFS 接口

定义在 `src/kernel/fortuna/fortunafs.h`：

- `fortunafs_mount(prefix)`：读 sector 0 的 FFS1 superblock，校验 root inode
  和根目录，注册文件；返回文件数，失败返回负错误码。
- `fortunafs_create(path)`：只接受 `/disk/<name>` 或 `disk/<name>`，创建空
  文件并注册 VFS；返回 0 或负错误。
- 磁盘节点读回调按 512 字节块、4 个直接块指针读取；写回调支持已有 size 内
  覆盖和 `offset == size` 的追加/扩展；截断回调只允许收缩。

FFS1 格式：sector 0 superblock，sector 1 是 16 个 32 字节 inode，sector 2
是根目录块，sector 3 起是文件数据。单文件最多 2 KiB；块分配靠扫描所有 inode
的直接块引用，没有块位图；根目录最多 16 项。没有删除、重命名、嵌套目录、
权限、fsck 和事务回滚。`mkffs.c` 是 host 端镜像生成器。

## 块缓存接口

定义在 `src/kernel/fortuna/block_cache.h`：

- `block_cache_init()`：清空 8 个槽和命中/缺失/写穿计数。
- `block_read(sector, buf)`：命中复制；缺失调用 `virtio_blk_read()` 并填槽。
- `block_write(sector, buf)`：先写穿到设备，成功后更新/填充缓存槽；
  设备失败时失效该槽并返回 -2。
- `block_cache_hits()` / `block_cache_misses()` / `block_cache_writes()`：
  返回计数，供 `SYS_BLOCK_STAT` 使用。

缓存 8 槽、512 B、round-robin 替换；没有 dirty 位、回写、预读或并发一致性。

## virtio-blk 接口

定义在 `src/kernel/fortuna/drivers/virtio_blk.h`：

- `virtio_blk_init()`：扫描 QEMU `virt` 的 8 个 virtio MMIO 槽，初始化
  legacy/modern 队列；找不到块设备或初始化失败返回 `-1`。
- `virtio_blk_read(sector, buf)`：读一个 512 字节扇区到 `buf`；成功 0，
  `-1` 参数/无设备，`-2` used ring 超时，`-3` used id 或设备状态错误。
- `virtio_blk_write(sector, buf)`：写一个 512 字节扇区；错误码同上。
- `virtio_blk_capacity()`：返回设备报告的 512 字节扇区数。
- `virtio_blk_base()` / `virtio_blk_version()`：返回 MMIO 基址和 version。

这是块设备内部接口，没有直接对用户的 syscall；FortunaFS 和块缓存
在它上面做单扇区读写。当前轮询、同步、单扇区。

## 中断接口

- `trap_init()`：设置 `stvec`。
- `timer_start()`：设置首个 SBI 定时器并打开 `sie.SSIE/STIE/SEIE`。
- `plic_init()` / `plic_handle()`：PLIC UART0 IRQ 10。
- `uart_enable_rx_irq()` / `uart_handle_irq()`：UART RX 中断，字符交给 `tty_input()`。

## F001/F002.1/F002.2 进程接口

定义在 `src/kernel/fortuna/process.h`，已链接进内核：

`process_system_init()`、`process_alloc()`、`process_release()`、`process_find()`、
`process_at()`、`process_capacity()`、`process_count()`、`process_current()`、
`process_set_current()`、`process_set_state()`、`process_current_set_state()`、
`process_state_name()`、`process_bind_thread()`。

`process_alloc()` 初始化独立 fd 表，`process_bind_thread(p, t)` 建立线程绑定；
`t=0` 是解绑，但只有已绑定时才成功。`process_release()` 拒绝释放仍绑定线程的
进程。`sched_switch()` 切到带进程的线程时同步 current process，切到 idle 时
清空。F002.2 的 `sched.c` 在线程状态切换点同步进程状态；`process->blocks`
在进入 BLOCKED 时递增。`process_set_current()` 仍不做上下文切换，也没有
`fork/wait`。

这些接口都是内核内部契约，不对外暴露。
