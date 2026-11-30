# Fortuna API

Fortuna 目前没有 HTTP API。syscall ABI 是 P2.2.2 的试验契约；shell 在 U-mode，
`SYS_EXEC` 能从 VFS 装入第二个 U-mode 程序。P4.1 另有内部 virtio-blk
块设备接口，P4.2 在它上面加只读 FortunaFS；都尚未暴露新的持久写 syscall。

## 调度接口

定义在 `src/kernel/fortuna/sched.h`。

| 函数 | 作用 |
| --- | --- |
| `sched_init()` | 清空线程表，建立 idle，当前线程设为 boot |
| `thread_create(fn, arg, priority)` | 建立静态栈上的内核线程，返回指针或 `0` |
| `thread_create_user(entry, stack_top, priority)` | 建立 U-mode 线程，初始 frame 在用户栈顶 |
| `thread_yield()` | 主动让出 CPU |
| `thread_sleep(ticks)` | 阻塞指定定时 tick |
| `thread_exit()` | 当前线程转 ZOMBIE，不再返回 |
| `sched_exit_current()` | trap 内把当前线程置 ZOMBIE 并请求重调度 |
| `sched_tick()` | 定时器 tick，推进时钟并唤醒到期线程 |
| `sched_on_trap(frame)` | trap 返回前决定是否换 frame |
| `sched_ticks()` | 返回累计 10 ms tick |
| `sched_thread_capacity()` | 返回静态线程槽数量 |
| `sched_thread_info(i, &prio, &state)` | 读取槽的优先级和状态；未使用返回 0 |
| `sched_state_name(state)` | 返回状态名 |

优先级范围 0..31，数值越大越高；idle 固定 0。线程状态是
`UNUSED / READY / RUNNING / BLOCKED / ZOMBIE`。

`thread_sleep/yield` 在 `wait_interrupt()` 中重新打开 `sstatus.SIE`；
这是阻塞 syscall 能从 trap 内被唤醒的必要条件。

## Sv32 接口

定义在 `src/kernel/fortuna/vm.h`：

- `vm_init()`：建根页表和用户二级表。
- `vm_enable()`：写 `satp`、`sfence.vma`，并设置 `sstatus.SUM`。
- `vm_user_code_writable()`：把 `0x81000000` 代码页临时改成 U|RW。
- `vm_user_code_executable()`：把代码页改回 U|RX，执行 `sfence.vma` 和 `fence.i`。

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

`a7` 是调用号；`ecall` 后 `sepc += 4`。用户指针只允许
`0x81000000..0x81002000`。`SYS_READ` 目前用 10 ms 轮询，不是等待队列。
`SYS_VFS_READ` 的 `a1` 是文件偏移，shell 用 `syscall4` 循环读到 EOF。

`SYS_EXEC` 只接受 `FEXE` 头 + 平铺 RV32 正文，正文最多 4092 字节；
入口是 `0x81000004`。它清空代码页、写入正文、切换 PTE 权限、清零 trap frame，
然后返回用户态。成功 exec 不返回；路径不存在、文件太大或缺 `FEXE` 头返回 -1。
没有 argv/envp，也没有 ELF 解析。

## 用户库

`src/kernel/fortuna/user/lib.h` 是 header-only 用户库，不链接 libc：

- `syscall3(a7, a0, a1, a2)` / `syscall4(a7, a0, a1, a2, a3)`：`ecall` 包装。
- `user_write/user_puts/user_read/user_exit/user_exec`：最小包装。
- `SYS_WRITE..SYS_EXEC` 常量。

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
- `vfs_register_file(name, size, inode, read)`：注册磁盘节点，`read` 是
  `(inode, offset, buf, len)` 回调。
- `vfs_lookup(path)`：精确查找，返回节点或 `0`；`/motd` 和 `motd` 等价。
- `vfs_at(index)`：按槽取已用节点；`vfs_capacity()` 返回 12。
- `vfs_read_node(node, offset, buf, len)`：统一按 offset 读取；ramfs 复制
  `.rodata`，磁盘节点调用回调。返回字节数或负错误。

`struct vfs_node` 有 `name/data/size/inode/read/used`；没有目录对象、fd、
权限和写。`ramfs_init()` 注册 `/motd`、`/README`、`/hello.txt`、`/exec`。
`fortunafs_mount("disk")` 把 FFS 根目录条目注册成 `/disk/<name>`。

## FortunaFS 接口

定义在 `src/kernel/fortuna/fortunafs.h`：

- `fortunafs_mount(prefix)`：读 sector 0 的 FFS1 superblock，校验 root inode
  和根目录，注册文件；返回文件数，失败返回负错误码。
- 磁盘节点读取回调内部按 512 字节块、4 个直接块指针读取；不暴露写接口。

FFS1 格式：sector 0 superblock，sector 1 是 16 个 32 字节 inode，sector 2
是根目录块，sector 3 起是文件数据。单文件最大 2 KiB；没有间接块、块位图、
写回、块缓存、权限和 fsck。`mkffs.c` 是 host 端镜像生成器。

## virtio-blk 接口

定义在 `src/kernel/fortuna/drivers/virtio_blk.h`：

- `virtio_blk_init()`：扫描 QEMU `virt` 的 8 个 virtio MMIO 槽，初始化
  legacy/modern 队列；找不到块设备或初始化失败返回 `-1`。
- `virtio_blk_read(sector, buf)`：读一个 512 字节扇区到 `buf`；成功 0，
  `-1` 参数/无设备，`-2` used ring 超时，`-3` used id 或设备状态错误。
- `virtio_blk_capacity()`：返回设备报告的 512 字节扇区数。
- `virtio_blk_base()` / `virtio_blk_version()`：返回 MMIO 基址和 version。

这是块设备内部接口，没有用户 syscall；FortunaFS 在它上面做只读解析。
当前只读、轮询、单扇区。

## 中断接口

- `trap_init()`：设置 `stvec`。
- `timer_start()`：设置首个 SBI 定时器并打开 `sie.SSIE/STIE/SEIE`。
- `plic_init()` / `plic_handle()`：PLIC UART0 IRQ 10。
- `uart_enable_rx_irq()` / `uart_handle_irq()`：UART RX 中断，字符交给 `tty_input()`。

## F001 进程接口

定义在 `src/kernel/fortuna/process.h`，当前仅用于 host 单测：

`process_system_init()`、`process_alloc()`、`process_release()`、`process_find()`、
`process_at()`、`process_capacity()`、`process_count()`、`process_current()`、
`process_set_current()`、`process_set_state()`、`process_current_set_state()`、
`process_state_name()`。

F001 的 `process_set_current()` 只改当前指针，不做上下文切换。它还没有和
`sched.c` 合并，也不是 syscall ABI。

这些接口都是内核内部契约，不对外暴露。
