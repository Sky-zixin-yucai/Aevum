# Fortuna API

Fortuna 目前没有 HTTP API。syscall ABI 是 P2.2.2 的试验契约；shell 在 U-mode，
`SYS_EXEC` 能从 VFS 装入第二个 U-mode 程序。P4.1 另有内部 virtio-blk
块设备接口，P4.2 增加 FortunaFS 读，P4.3 增加单扇区写、块缓存和
`SYS_VFS_WRITE` 覆盖写，P4.4 增加 `SYS_VFS_CREATE/APPEND/TRUNCATE` 和
FortunaFS 的 inode/目录回写，P5.0 增加 fd ABI，F002.1 把 fd 表挂进进程并
增加 `SYS_GETPID/SYS_THREAD_PID`，F002.2 同步进程状态并增加
`SYS_PROC_STATE/SYS_PROC_BLOCKS`，F003.1 增加每进程 Sv32 页表、
`SYS_FORK/SYS_WAIT` 和每线程内核栈，F003.2 增加匿名 pipe、`SYS_DUP/SYS_DUP2`
和 shell 的 `|`/`>`，F003.3 增加 `SYS_KILL/SYS_SIG_PENDING/SYS_SIG_LAST/
SYS_SLEEP` 和默认信号终止，F003.4 增加 `SYS_PROC_PPID`、父进程退出后的
直接子进程 reparent 和 shell `ppid/orphan`，F003.5 增加
`SYS_SIGACTION/SYS_SIGRETURN` 和用户态信号 handler，F003.6 增加
`SYS_SIGPROCMASK`、每进程信号屏蔽字和 `SIG_IGN`，F003.7 增加无读端 pipe 的
`SIGPIPE(13)` 投递，F003.8 增加原子屏蔽字替换的 `SYS_SIGSUSPEND`，
F003.9 增加查询 blocked pending 集合的 `SYS_SIGPENDING`，F003.10 增加等待并
原子取走 blocked pending 的 `SYS_SIGWAIT`，F003.11 让 `SIG_IGN` 在信号生成时
丢弃并清理已 pending 的同号信号，F003.12 增加 `EINTR(-3)`、
`SYS_SIGACTION_FLAGS` 和 `SA_RESTART`，F003.13 增加 `SYS_SIGALTSTACK` 和
`SA_ONSTACK`，F003.14 增加 `SIGSTOP/SIGCONT` 的冻结与恢复，F003.15 增加
`SYS_GETPGID/SYS_SETPGID/SYS_GETSID/SYS_SETSID` 和 `SYS_KILL` 的组寻址，
F003.16 增加 shell 的 `cmd > path`/`cmd < path`，复用 fd ABI，没有新 syscall；
F003.17 把无读端 pipe 写的公开错误码改为 `EPIPE(-32)`，同时保留 `SIGPIPE`；
F003.18 增加 shell `cmd >> path` 和 `FD_APPEND(4u)`，复用 fd ABI，没有新
syscall；F003.19 增加 `SYS_VFS_REMOVE(49)`，只删除已挂载的可写普通文件；
F003.20 增加 `SYS_VFS_RENAME(50)`，在同层目录内重命名普通文件；F003.21 增加
`SYS_TCGETPGRP(51)`/`SYS_TCSETPGRP(52)`，查询和设置控制终端会话的前台进程组；
F003.25 增加 `SIGTSTP(20)`/`SIGTTIN(21)`/`SIGTTOU(22)` 的默认停止和后台 TTY
读写拦截，复用 `SYS_KILL` 与既有 read/write，没有新 syscall；F003.27 给
`SYS_WAIT` 增加 `a2=options` 的 `WUNTRACED/WCONTINUED` 事件，并让
`SYS_TCSETPGRP` 对后台调用者投 `SIGTTOU` 后返回 -3，没有新 syscall 号。

## 调度接口

定义在 `src/kernel/fortuna/sched.h`。

| 函数 | 作用 |
| --- | --- |
| `sched_init()` | 清空线程表，建立 idle，当前线程设为 boot |
| `thread_create(fn, arg, priority)` | 建立静态栈上的内核线程，返回指针或 `0` |
| `thread_create_user(entry, stack_top, priority, process)` | 建立 U-mode 线程并绑定进程；trap frame 放在该线程内核栈，`process` 必须非空 |
| `thread_fork_user(parent, process, priority)` | 复制父 trap frame 到子线程内核栈，`a0=0`；返回子线程或 `0` |
| `sched_release_thread(t)` | 回收非当前且已 ZOMBIE 的线程槽；成功 0，失败 -1 |
| `sched_wake_process(p)` | 把阻塞中的绑定线程置 READY 并请求重调度 |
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
| `sched_stop_process(p)` | F003.14 冻结进程和绑定线程为 STOPPED；新冻结返回 1，已停 0，失败 -1 |
| `sched_continue_process(p)` | F003.14 把 STOPPED 线程放回 READY 并请求调度；未停返回 0 |
| `sched_state_name(state)` | 返回状态名 |

优先级范围 0..31，数值越大越高；idle 固定 0。线程状态是
`UNUSED / READY / RUNNING / BLOCKED / ZOMBIE / STOPPED`。`sched_continue_process`
不直接置 RUNNING，恢复后仍要竞争 CPU。

`thread_sleep/yield` 在 `wait_interrupt()` 中重新打开 `sstatus.SIE`；
这是阻塞 syscall 能从 trap 内被唤醒的必要条件。

## 进程组/会话接口

定义在 `src/kernel/fortuna/process.h`。`process` 的 `pgid/sid` 在分配时
都等于自己的 PID，`fork` 继承父进程值，`process_clear()` 清零。

| 函数 | 作用 |
| --- | --- |
| `process_getpgid(p)` | 返回进程组 ID；空进程 0 |
| `process_getsid(p)` | 返回会话 ID；空进程 0 |
| `process_setpgid(p, pgid)` | 改组；拒绝会话组长、跨会话组和不存在的组，`pgid==p->pid` 可新建组；0/-1 |
| `process_setsid(p)` | 新建会话；已是组长返回 -1，成功置 `sid=pgid=pid` |
| `process_group_exists(pgid)` | 是否有活进程属于该组 |
| `process_group_in_session(pgid, sid)` | 是否有非 ZOMBIE 成员同时属于该组和该会话 |
| `process_session_exists(sid)` | 是否有活进程属于该会话 |
| `process_signal_can_send_group(sender,target)` | 组信号权限：同一会话即可，不要求父子 |
| `process_signal_can_send(sender,target)` | 单进程信号权限：自己或直接子进程 |

组是 PID 命名空间里的软集合，没有独立 `struct pgrp`；组是否存在靠扫描
16 个进程槽。会话同理。F003.21 增加控制终端会话和前台组，但组仍然只是
扫描得到的集合，没有独立作业对象和孤儿组规则。

## Sv32 接口

定义在 `src/kernel/fortuna/vm.h`：

- `vm_init()`：建立内核根页表 `kernel_pt`，映射 PLIC/UART、`0x80000000` 4 MiB
  内核大页和 `0x81000000` 引导镜像大页。
- `vm_enable()`：写 `satp`、`sfence.vma`，并设置 `sstatus.SUM`。
- `vm_space_create_image(space, slot, src, size)`：按进程槽清代码五页和栈页，
  复制用户镜像，建 7 项二级页表；代码五页 `0x81000000..0x81004fff` 为 U|RX，
  第 5 项 `0x81005000` 保持 0 作为 guard，栈页 `0x81006000..0x81006fff` 为 U|RW。
- `vm_space_clone(dst, src, slot)`：深拷贝父进程代码五页和栈页到目标槽，
  建独立根表和二级表；`fork` 使用。
- `vm_space_free(space)`：清 `used`，页帧留给同槽下一次创建；不释放堆。
- `vm_space_activate(space)`：切到该进程根表；`space=0` 回内核根表。
- `vm_space_code_writable(space)` / `vm_space_code_executable(space)`：把当前
  进程**第一页**代码在 U|RW / U|RX 之间切换，供 4 KiB `FEXE` 装入。

每个 `struct vm_space` 保存 `root_pa/l1_pa/code_pa/stack_pa/slot/used`；
`VM_SPACE_MAX=16`，按 16 个进程槽静态分配，没有 `vm_map/vm_unmap`、按需分页
和页错误处理。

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
| 19 | `SYS_FD_READ` | `a0=fd`，`a1=缓冲`，`a2=长度` | 读取字节数；pipe 阻塞后被信号打断 -3；失败 -1 |
| 20 | `SYS_FD_WRITE` | `a0=fd`，`a1=缓冲`，`a2=长度` | 写入字节数；pipe 阻塞后被信号打断 -3；无读端 pipe 发 SIGPIPE 并返回 EPIPE(-32)；失败 -1 |
| 21 | `SYS_FD_SEEK` | `a0=fd`，`a1=offset` | 0/-1；不能越过文件大小 |
| 22 | `SYS_GETPID` | 无 | 当前进程 PID；无进程 -1 |
| 23 | `SYS_THREAD_PID` | `a0=线程槽` | 绑定 PID；idle/无效槽 0 |
| 24 | `SYS_PROC_STATE` | `a0=线程槽` | 进程状态；无进程 0 |
| 25 | `SYS_PROC_BLOCKS` | `a0=线程槽` | 进入 BLOCKED 的累计次数 |
| 26 | `SYS_FORK` | 无 | 父进程返回子 PID；子进程返回 0；失败 -1 |
| 27 | `SYS_WAIT` | `a0=子 PID（0=任意）`，`a1=退出码指针`，`a2=options`（0/1/2/3） | 被回收子 PID；报告事件时仍是该 PID，`code` 为 STOP `0x40000000\|sig` 或 CONT `0x20000000`；被信号打断 -3；无子/失败 -1 |
| 28 | `SYS_PIPE` | `a0=两个 u32 的用户指针` | 0；失败 -1 |
| 29 | `SYS_DUP` | `a0=fd` | 新 fd；失败 -1 |
| 30 | `SYS_DUP2` | `a0=fd`，`a1=newfd` | newfd；失败 -1 |
| 31 | `SYS_PIPE_COUNT` | 无 | 当前存活 pipe 对象数 |
| 32 | `SYS_KILL` | `a0=pid`，`a1=sig` | 0/-1；sig=0 只探活；`pid>0` 单进程、0 当前组、<0 组 `-pid`；19 冻结、18 恢复、9 先解冻 |
| 33 | `SYS_SIG_PENDING` | 无 | 当前 pending 位图 |
| 34 | `SYS_SIG_LAST` | 无 | 最近一次收到的信号号 |
| 35 | `SYS_SLEEP` | `a0=ticks` | 0；可投递信号在进入或睡眠中到达返回 -3 |
| 36 | `SYS_PROC_PPID` | `a0=线程槽` | 绑定进程的父 PID；无父/无效槽 0 |
| 37 | `SYS_SIGACTION` | `a0=sig`，`a1=handler` | 0；非法信号/非法 handler -1；等价 flags=0 |
| 38 | `SYS_SIGRETURN` | `a0=signal_frame` | 成功恢复后不返回用户调用点；失败 -1 |
| 39 | `SYS_SIGPROCMASK` | `a0=how`，`a1=mask`，`a2=oldp` | 0；非法 how/oldp -1 |
| 40 | `SYS_SIGSUSPEND` | `a0=mask` | 等到可投递信号后返回 -1；无效进程 -1 |
| 41 | `SYS_SIGPENDING` | `a0=u32 *set` | 0；空指针/越界指针/无效进程 -1 |
| 42 | `SYS_SIGWAIT` | `a0=set`，`a1=u32 *sig` | 取到信号返回 0；非法集合/指针/被其他信号打断 -1 |
| 43 | `SYS_SIGACTION_FLAGS` | `a0=sig`，`a1=handler`，`a2=flags` | 0；接受 `SA_RESTART=1`/`SA_ONSTACK=2`，非法参数 -1 |
| 44 | `SYS_SIGALTSTACK` | `a0=base`，`a1=size`，`a2=oldp` | 0；`base=size=0` 关闭；非空区间非法/`oldp` 非法 -1 |
| 45 | `SYS_GETPGID` | `a0=pid（0=自己）` | 进程组 ID；非自己或直接子进程 -1 |
| 46 | `SYS_SETPGID` | `a0=pid（0=自己）`，`a1=pgid（0=目标 pid）` | 0；会话组长/跨会话/不存在组 -1 |
| 47 | `SYS_GETSID` | `a0=pid（0=自己）` | 会话 ID；非自己或直接子进程 -1 |
| 48 | `SYS_SETSID` | 无 | 新会话 ID；已是组长 -1 |
| 49 | `SYS_VFS_REMOVE` | `a0=路径` | 0；非 `/disk` 普通文件/未挂载/不存在 -1 |
| 50 | `SYS_VFS_RENAME` | `a0=旧路径`，`a1=新路径` | 0；非 `/disk` 普通文件/目标已存在/嵌套路径/未挂载 -1 |
| 51 | `SYS_TCGETPGRP` | `a0=fd` | 控制会话前台组；fd 不是 TTY/非控制会话 -1 |
| 52 | `SYS_TCSETPGRP` | `a0=fd`，`a1=pgid` | 0；fd 不是 TTY/非控制会话/跨会话组/不存在组/`pgid=0` -1 |

`a7` 是调用号；`ecall` 后 `sepc += 4`。用户指针只允许代码
`0x81000000..0x81004fff` 或用户栈 `0x81006000..0x81007000`，guard 不接受。
`SYS_READ` 目前用 10 ms 轮询，不是等待队列。
`SYS_VFS_READ` 的 `a1` 是文件偏移，shell 用 `syscall4` 循环读到 EOF。
`SYS_VFS_WRITE` 只覆盖已有文件大小内的字节，`a1 + a3` 不能超过文件大小；
它不改变 inode 的 size/blocks。`SYS_BLOCK_STAT` 用于 `cache` 命令。
`SYS_VFS_CREATE` 只接受 `/disk/<name>` 或 `disk/<name>`，名字不能含 `/`；
路径受 `VFS_NAME_MAX=24` 限制，`/disk/<name>` 最多 24 个字符（带前导斜杠时
name 最多 18 个字符）。
`SYS_VFS_APPEND` 从当前 node size 追加，单文件上限 2048 B；成功后由 VFS 递增
node size，调用方不再重复设置尺寸。`SYS_VFS_TRUNCATE` 只允许把文件缩短到新
大小，不能扩大。

`SYS_VFS_REMOVE` 只接受 `/disk/<name>` 或 `disk/<name>` 的已挂载普通文件；
目录、ramfs 只读节点、不存在路径和未挂载磁盘都返回 -1。成功时
`fortunafs_remove()` 把后续 32 B 目录项前移、末项清零并缩短根目录，再清零
目标 inode 的 `mode/size/blocks/direct` 并 `save_inode`，最后
`vfs_unregister()` 清空静态节点。它不检查是否有打开 fd：删除后旧 fd 仍指向
已注销节点，后续读写返回 -1。数据块靠 `block_in_use()` 扫描 inode 表自然
释放；根目录自身的 inode 不回收。

`SYS_VFS_RENAME` 只接受同层 `/disk/<old>` 到 `/disk/<new>` 的可写普通文件，
目标必须不存在；同名调用返回 0。成功时 `fortunafs_rename()` 原地改写 32 B
目录项的名称，根目录大小、inode、数据块和 inode 表都不变；随后
`vfs_rename()` 在同一个静态槽内改节点名，不消耗额外 VFS 容量。目录、ramfs
只读节点、不存在源、含 `/` 的嵌套目标和已存在目标都返回 -1。磁盘写失败时
VFS 名称回滚到旧名；成功路径上没有目录项移动或 inode 改写。

`SYS_TCGETPGRP` 只检查 `a0` 在当前进程 fd 表里是否仍为 TTY 类型，返回调用者
`sid` 对应的控制终端前台组；调用者不属于 console 控制会话时返回 -1。
`SYS_TCSETPGRP` 额外要求目标 `pgid` 非 0、仍有非 ZOMBIE 成员且与调用者同
会话；成功只改 `tty.c` 的 `console_fg_pgrp`，不停止任何进程。`setsid` 后
`sid` 不再等于 console 会话，两个调用都返回 -1。F003.25 起 TTY 读写会按
前台组拦截：后台组读 fd0 投 `SIGTTIN`，写 fd1/fd2 投 `SIGTTOU`，系统调用
返回 -3，默认动作是停止；`SIG_IGN` 时放行。F003.27 起 `tcsetpgrp` 会检查
调用者组是否在前台：不在前台且 SIGTTOU 既未 `SIG_IGN` 也未屏蔽时，向调用者
投 `SIGTTOU` 并返回 -3；忽略或屏蔽 TTOU 时允许改前台组，shell 用它收回终端。

`SYS_OPEN` 的 flags 是 `0=FD_RDONLY`、`1=FD_WRONLY`、`2=FD_RDWR`，
`4=FD_APPEND`。`FD_APPEND` 只能与 `FD_WRONLY` 或 `FD_RDWR` 组合；打开时
offset 设到 EOF，写操作从文件末尾追加，不修改已有内容。每个进程有
固定 8 槽 fd 表，`0/1/2` 在进程分配时预置为 TTY stdin/stdout/stderr；打开成功
返回最小空槽，失败 -1。`SYS_FD_READ/WRITE` 用 fd 自己的 offset，成功返回字节数，
越界/权限不符返回 -1；`SYS_FD_SEEK` 只允许 `offset <= 文件大小`。`SYS_CLOSE` 关闭后，
重复关闭和继续读写都返回 -1。fd 表取自 `process_current()->fds`，没有当前进程
时这些调用返回 -1。

`SYS_PIPE(a0=fds_ptr)` 在当前进程 fd 表分配读/写端点，把两个 fd 写回用户
`u32[2]`，返回 0；槽不足或 pipe 池满返回 -1。`SYS_DUP(a0=fd)` 复制到最小空槽，
`SYS_DUP2(a0=fd, a1=newfd)` 覆盖目标槽，pipe 端点引用计数随之递增/递减。
`SYS_FD_READ/WRITE` 对 pipe：空且有写端、满且有读端时先返回内部
`PIPE_WOULD_BLOCK`，`SYS_FD_READ/WRITE` 随后每 10 ms 睡眠重试；已经进入阻塞
状态后若出现可投递信号，返回 `-3`。第一次非阻塞访问不检查信号，所以普通
文件和已有数据不会被 pending 信号误伤；写端全关后读到 0；读端全关后写会给
当前进程置 `SIGPIPE(13)` 并返回 `EPIPE(-32)`，默认终止，`SIG_IGN` 或屏蔽
SIGPIPE 时返回 -32。
`SYS_PIPE_COUNT` 返回 4 个静态 pipe 对象中的存活数，供 `cache` 验证回收。

`SYS_KILL(a0=pid, a1=sig)` 按有符号 PID 解释目标。`pid>0` 是单进程，
权限仍是“自己或直接子进程”；`pid==0` 是当前进程所在组；`pid<0` 是组
`-pid`。组发送要求发送者与目标同会话，逐个匹配 `pgid`、排除 UNUSED/
ZOMBIE，至少投递一个才返回 0；跨会话、组不存在或全部成员不可投递返回
-1。没有 POSIX“`pid==-1` 表示所有进程”的扩展，`-1` 只是组 1。
`sig=0` 也在同一寻址范围探活并返回 0/-1。越界信号号返回 -1。
`sig=19(SIGSTOP)` 立即把目标从 READY/RUNNING/BLOCKED 冻结为 STOPPED，
清理该信号的 pending 位并让调度器切走；`sig=18(SIGCONT)` 把 STOPPED 目标放回
READY 并投递 SIGCONT，handler 可捕获，DFL/IGN 时忽略；`sig=9(SIGKILL)` 对
STOPPED 目标先解冻再投递。组 STOP/CONT/KILL 对组内每个匹配进程重复上述
单进程动作。目标 BLOCKED 时其他信号仍先唤醒它；目标在返回
U-mode 前处理 pending：SIGCHLD 和默认 SIGCONT 丢弃；SIGTSTP(20)/SIGTTIN(21)/
SIGTTOU(22) 的 `SIG_DFL` 把进程冻结为 STOPPED，`SIG_IGN` 丢弃；其余
（含 SIGPIPE）按默认动作终止，`exit_code=0x80000000|sig`。
`SYS_SIG_PENDING` 返回当前进程 pending 位图，`SYS_SIG_LAST` 返回最近信号号。
`SYS_SLEEP(a0=ticks)` 进入前检查可投递信号，命中返回 `-3`；睡眠结束后再检查
一次，命中同样返回 `-3`。当前进程没有 SIGCHLD handler 或 handler 为
`SIG_IGN` 时排除 SIGCHLD，有真实 handler 时不排除；ticks 上限 1,000,000。
F003.5 增加最小用户 handler、`SYS_SIGACTION/SYS_SIGRETURN`，F003.6 增加屏蔽字、
`SIG_IGN` 和 `SYS_SIGPROCMASK`；F003.7 增加无读端 pipe 的 `SIGPIPE(13)`；
F003.12 增加 `EINTR(-3)`、`SYS_SIGACTION_FLAGS` 和 `SA_RESTART`；F003.13
增加 `SYS_SIGALTSTACK` 和 `SA_ONSTACK`；F003.14 增加 `SIGSTOP/SIGCONT` 和
STOPPED；F003.15 增加进程组/会话 syscall 和组信号；F003.17 增加无读端
`EPIPE(-32)`。F003.21 增加控制终端会话和前台组；F003.25 增加
`SIGTSTP/SIGTTIN/SIGTTOU` 的默认停止和 TTY 前后台读写拦截；F003.27 增加
wait 的 STOPPED/CONTINUED 事件、`tcsetpgrp` 后台 `SIGTTOU` 检查和 shell
4 槽 `jobs/fg/bg` 作业表。仍没有完整 POSIX 作业控制、信号排队和停止原因恢复。

`SYS_GETPID` 返回当前进程 PID；`SYS_THREAD_PID` 返回线程槽绑定的 PID，
idle 线程没有进程返回 0。`SYS_PROC_STATE` 返回绑定进程的状态，
`SYS_PROC_BLOCKS` 返回进入 BLOCKED 的累计次数；两者对 idle/无效槽返回 0。
TTY 轮询每 10 ms 阻塞一次，所以 `SYS_PROC_BLOCKS` 统计的是 sleep 次数。

`SYS_EXEC` 只接受 `FEXE` 头 + 平铺 RV32 正文，正文最多 4092 字节，只装入
代码第一页；入口是 `0x81000004`。它清空代码页、写入正文、切换 PTE 权限、
清零 trap frame，保留 `x2=0x81007000`，然后返回用户态。成功 exec 不返回；
路径不存在、文件太大或缺 `FEXE` 头返回 -1。没有 argv/envp，也没有 ELF 解析。

`SYS_FORK` 深拷贝父进程五页用户代码、一页用户栈和 8 槽 fd 表，给子进程分配
新 PCB、新页表和新线程；父进程 trap frame 的 `a0` 是子 PID，子进程从 `ecall`
后继续且 `a0=0`。子线程优先级继承父线程，内核栈是新的 4 KiB 槽。失败返回 -1，
已分配的页表和 PCB 回滚。

`SYS_WAIT(pid, code_ptr, options)` 的 `pid=0` 表示任意子进程；`code_ptr` 必须
是可写用户 4 字节范围，退出码在回收子进程时写入。`options` 只接受
`WUNTRACED(1)`、`WCONTINUED(2)` 及其组合，其他位返回 -1；0 保持只等退出。
父进程没有可回收子进程时置 `waiting_child` 并阻塞睡眠，子进程 `SYS_EXIT`
保存退出码并唤醒父进程。父进程退出或信号终止时，直接子进程 reparent 到
PID 1；PID 1 自身退出或不可用时新父为 0。`SYS_WAIT` 的睡眠用 1 tick 重查，
覆盖“已置 waiting_child 但尚未 BLOCKED”时子进程退出的丢唤醒窗口。回收会
释放子线程槽、解绑进程/线程、释放 vm space 并清零 PCB；返回子 PID。等待中
出现可投递信号时清 `waiting_child` 并返回 `-3`，子进程仍可稍后再回收；
没有 timeout 或非阻塞 `wait`。

`WUNTRACED` 让 wait 报告已停止子进程而不回收它，`code` 写成
`0x40000000|stop_sig`；`WCONTINUED` 让 wait 报告被 SIGCONT 恢复的子进程，
`code=0x20000000`。候选选择先取未报告的 continued，再取 stopped；报告后
清 `stop_sig` 或 `continued`，避免重复上报。两个事件都不是队列：未报告的
停止会被后续 SIGCONT 清掉，多个事件也只保留一个标志。停止原因没有保存
冻结前的 READY/BLOCKED 状态。

`SYS_SIGACTION(sig, handler)` 只允许 1..31 中除 `SIGKILL(9)`、`SIGSTOP(19)`
之外的信号；`handler=0` 是 `SIG_DFL`，`handler=1` 是 `SIG_IGN`，其他非零
值必须是用户代码 `0x81000000..0x81004fff` 内且 2 B 对齐的地址。
`SYS_SIGRETURN(frame)` 只允许正在 handler 中的进程调用；`frame` 必须在用户
栈 `0x81006000..0x81006fff`、4 B 对齐、magic 为 `0x53494746`，保存的
`sepc`/sp 必须落在用户代码/栈范围。成功时内核恢复帧里的 regs/sepc，并强制
`sstatus=SPIE|SUM`；失败返回 -1。用户 handler ABI 是 `handler(sig, frame)`，
返回前必须调 `user_sigreturn(frame)`。`in_handler` 非 0 时除 `SIGKILL` 外的
新信号延迟到 `sigreturn` 后；`SIGKILL` 始终默认终止。`SIG_IGN` 在信号生成
时直接丢弃，不进入 pending；把已有信号改为 `SIG_IGN` 时也会清掉该信号的
pending。`SIG_LAST` 仍记录最近一次发送。不影响 SIGKILL。
`SYS_SIGACTION_FLAGS(sig, handler, flags)` 与 `SYS_SIGACTION` 的同参数部分
一致，额外接受 `SA_RESTART=1` 和 `SA_ONSTACK=2`，其他位返回 -1；设成
`SIG_DFL/SIG_IGN` 时内核把 flags 清 0。`fork` 复制每信号 flags，`exec` 清空。
`signal_frame` 为 148 B：除 regs/sepc/magic 外还带 `restart_pc/restart_a0/flags`。
系统调用返回 `-3` 时 `restart_pc` 指向该 `ecall`、`restart_a0` 是原始 `a0`；
`sigreturn` 若该信号带 `SA_RESTART`，把 `sepc` 指回 `restart_pc`、恢复原始
`a0` 重执行，否则保留 `-3`。

`SYS_SIGALTSTACK(base, size, oldp)` 为当前进程设置备用信号栈。
`base=size=0` 表示关闭；非空区间要求 `base`/`size` 都 16 B 对齐、`size`
至少 256 B、完全落在 `0x81006000..0x81007000` 的用户栈页内。`oldp` 非空时
必须是用户栈上容纳两个 `u32` 的可写范围，成功时依次写回旧 `base`、`size`。
handler 正在备用栈上运行时修改返回 -1。成功返回 0，无效进程、非法区间、
非法 `oldp` 或修改发生在 handler 期间返回 -1。
带 `SA_ONSTACK` 的 handler 把 148 B 信号帧放到 `base+size` 顶部，handler
内的 `sp` 从该帧下方开始；`sigreturn` 恢复原 `sp` 后回到普通栈。未设置备用
栈或信号不带 `SA_ONSTACK` 时仍使用原用户栈。`fork` 复制区间，子进程
`active=0`；`exec` 清空。

`SYS_SIGPROCMASK(how, mask, oldp)` 修改当前进程的信号屏蔽字。`how`：
`SIG_BLOCK=0` 并集、`SIG_UNBLOCK=1` 差集、`SIG_SETMASK=2` 替换；`mask`
的 bit `sig-1` 对应 1..31 号信号。`oldp=0` 表示不返回旧掩码，否则必须指向
用户栈上的 4 B 可写地址，成功时写入旧掩码。成功返回 0，非法 `how`、非法
`oldp` 或无效进程返回 -1。`SIGKILL/SIGSTOP` 位会被强制清掉，不能屏蔽；
被屏蔽的信号留在 pending，解除屏蔽后下一次返回 U-mode 才投递。`fork` 复制
屏蔽字，`exec` 保留屏蔽字，`process_signal_reset` 只清 handler 表。
`SYS_SLEEP` 用 `pending & ~sig_blocked` 判断，`SIGCHLD` 在 `SIG_DFL` 或
`SIG_IGN` 下不打断睡眠。

`SYS_SIGSUSPEND(mask)` 原子地把当前屏蔽字替换为 `mask`（同样清掉
`SIGKILL/SIGSTOP` 位），阻塞到出现一个“会被投递”的未屏蔽信号，然后恢复
调用前的屏蔽字并返回 -1。`SIG_IGN` 信号不进入 pending，不会打断等待；
真实 handler、默认终止和 `SIGKILL` 会结束等待。`SIGINT` 在
handler 中运行后，`sigreturn` 回到 `SIGSUSPEND` 的下一条用户指令，`a0=-1`。
没有 `errno`，也没有超时。`sigwait` 见下节；`SIGSUSPEND` 不是可重启系统
调用，`SA_RESTART` 不改变它返回 -1 的约定；备用信号栈由
`SYS_SIGALTSTACK` 配置，只影响带 `SA_ONSTACK` 的 handler。

`SYS_SIGPENDING(set)` 把当前进程的 `pending & sig_blocked` 写到用户栈上的
`u32`，成功返回 0。它只读、不消费信号；`SIG_IGN` 信号在生成时已被丢弃，
不会出现在集合里。空指针、越界指针或无效进程返回 -1。
`SIGKILL/SIGSTOP` 不会被屏蔽，也不会出现在集合里。
查询本身不改变调度状态；等待由 `SYS_SIGSUSPEND` 或 `SYS_SIGWAIT` 负责。

`SYS_SIGWAIT(set, sig)` 等待并取走 `set` 里最低的 blocked pending 信号。
`set` 必须非空，且每一位都要被当前 `sig_blocked` 覆盖；否则返回 -1，
避免把本该投递给 handler 的未屏蔽信号偷走。`sig` 必须指向用户栈上的 4 B
可写地址，成功时写入信号号并返回 0。内核每 tick 检查 `pending & set`，
取走时清对应 pending 位并更新 `SIG_LAST`；屏蔽字不变，也不运行 handler。
如果等待期间出现其他可投递的非 ignored 信号（包括 `SIGKILL`），先返回 -1，
由返回 U-mode 的统一路径处理。集合为空、包含 `SIGKILL/SIGSTOP`、空指针、
越界指针或无效进程均返回 -1。它没有超时、`errno`；`SIG_IGN` 信号已在生成
时丢弃，不会留在 `set` 可取的 pending 中。
`/sigwaittest` 覆盖阻塞等待、已有 pending 的立即取走和屏蔽字保持不变。

## 用户库

`src/kernel/fortuna/user/lib.h` 是 header-only 用户库，不链接 libc：

- `syscall3(a7, a0, a1, a2)` / `syscall4(a7, a0, a1, a2, a3)`：`ecall` 包装。
- `user_write/user_puts/user_read/user_exit/user_exec/user_vfs_write/user_block_stat/
  user_vfs_create/user_vfs_append/user_vfs_truncate`：最小包装。
- `user_open/user_close/user_fd_read/user_fd_write/user_fd_seek`：P5.0 fd 包装。
- `user_getpid/user_thread_pid/user_proc_state/user_proc_blocks`：F002.1/F002.2 PID
  与进程状态包装。
- `user_fork/user_wait`：F003.1 的 fork/wait 包装；`user_wait(pid, &code)`。
- `user_pipe/user_dup/user_dup2/user_pipe_count`：F003.2 pipe、fd 复制和存活计数。
- `user_kill/user_sig_pending/user_sig_last/user_sleep`：F003.3 信号发送、状态
  查询和按 tick 睡眠；`user_kill(pid, 0)` 用来探活。
- `user_proc_ppid(index)`：F003.4 按线程槽读取绑定进程的父 PID，无父返回 0。
- `user_sigaction(sig, handler)` / `user_sigreturn(frame)`：F003.5 注册 handler
  和从 handler 返回；`struct user_sigframe` 与内核 `struct signal_frame` 同布局，
  `SIG_DFL` 为 0，`SIG_IGN` 为 1。F003.12 起帧为 148 B，带
  `restart_pc/restart_a0/flags`。
- `user_sigaction_flags(sig, handler, flags)`：F003.12 走
  `SYS_SIGACTION_FLAGS`，`SA_RESTART=1u` 表示阻塞调用被该信号打断后自动重执行；
  F003.13 增加 `SA_ONSTACK=2u`，表示 handler 使用备用栈。
- `user_sigaltstack(base, size, oldp)`：F003.13 走 `SYS_SIGALTSTACK`，设置或
  关闭备用栈；`oldp` 可为 0，或用户栈上容纳两个 `u32` 的可写范围。
- `user_sigprocmask(how, mask, oldp)`：F003.6 修改信号屏蔽字，`SIG_BLOCK/
  SIG_UNBLOCK/SIG_SETMASK` 为 0/1/2；`oldp` 可为 0 或用户栈上的 `u32`。
- `user_sigsuspend(mask)`：F003.8 原子替换屏蔽字并等待可投递信号，返回 -1。
- `user_sigpending(set)`：F003.9 把 blocked pending 位图写到用户栈 `u32`，
  成功 0，非法指针或无效进程 -1。
- `user_sigwait(set, sig)`：F003.10 等待并取走 `set` 中最低的 blocked pending，
  成功 0 并把信号号写入用户栈 `u32`；非法集合/指针或被其他信号打断 -1。
- `user_getpgid(pid)` / `user_setpgid(pid, pgid)` / `user_getsid(pid)` /
  `user_setsid()`：F003.15 走 45–48，`pid=0` 表示自己，`setpgid` 的
  `pgid=0` 表示使用目标 PID。
- `user_tcgetpgrp(fd)` / `user_tcsetpgrp(fd, pgid)`：F003.21 走 51/52，
  `fd` 必须是当前仍为 TTY 的 fd；`tcsetpgrp` 只接受控制会话内已存在的组，
  成功 0，否则 -1。
- `SIGINT/SIGKILL/SIGPIPE/SIGTERM/SIGCHLD/SIGCONT/SIGSTOP` 以及
  `SIGTSTP/SIGTTIN/SIGTTOU`：用户信号常量与内核 `FORTUNA_SIG*` 对齐；
  `SIGPIPE` 由无读端 pipe
  写入触发，`SIGCONT` 为 18、`SIGSTOP` 为 19，F003.14 由 `kill` 触发冻结/
  恢复。F003.25 的 `SIGTSTP` 为 20、`SIGTTIN` 为 21、`SIGTTOU` 为 22，
  默认动作是停止；后台 TTY 读/写分别生成 TTIN/TTOU。
- `EPIPE` 为 -32：F003.17 的无读端 pipe 写返回码；`SIG_IGN` 或屏蔽 SIGPIPE
  时不终止，用户据此区分 EPIPE 与普通 -1。
- `SYS_WRITE..SYS_PIPE_COUNT`、`SYS_SIGACTION_FLAGS`、`SYS_SIGALTSTACK`、
  `SYS_GETPGID..SYS_SETSID`、`SYS_TCGETPGRP/SYS_TCSETPGRP` 常量；
  `FD_RDONLY/FD_WRONLY/FD_RDWR/FD_APPEND` flags；`SA_RESTART` 为 1、
`SA_ONSTACK` 为 2。

shell 和 `user/exec.c` 都只用这一个头，不依赖内核内部头文件。

## TTY 接口

定义在 `src/kernel/fortuna/tty.h`：

- `tty_init()`：清编辑行、输入队列、中断标志和 console 会话/前台组。
- `tty_input(c)`：UART IRQ 调用；处理回显、退格、Ctrl-C、回车入队。
- `tty_read_line(buf, cap)`：`SYS_READ` 调用；返回行长度，Ctrl-C 返回 `-1`。
  队列空时 `thread_sleep(1)`。
- `tty_claim_controlling(sid, pgid)`：F003.21 由 PID 1 启动时调用，记录
  console 控制会话和初始前台组；重复认领返回 -1。
- `tty_foreground_pgrp(sid)`：`sid` 等于 console 会话时返回前台组，否则 0。
- `tty_set_foreground(sid, pgid)`：只允许 console 会话改前台组；参数非法 -1。
- `tty_process_is_foreground(p)` / `tty_check_read(p)` / `tty_check_write(p)`：
  F003.25 判断控制会话内的前台组；后台读/写分别投 `SIGTTIN/SIGTTOU`，
  已设为 `SIG_IGN` 时放行。

TTY 只有 canonical 行输入，没有 raw 模式、终端属性和 Ctrl-Z 信号生成。
F003.21 的控制终端会话在 F003.25 起参与 I/O 路径：后台组不能直接读写
console，但通过 `SIG_IGN` 可以放行；没有等待队列，`SIGTTIN/SIGTTOU`
被屏蔽时只返回 -3 并保留 pending。

## VFS/ramfs/FortunaFS 接口

定义在 `src/kernel/fortuna/vfs.h`：

- `vfs_init()`：清空 22 个静态节点。
- `vfs_register(name, data, size)`：注册一个 ramfs 平铺节点；去前导 `/`，
  拒绝重名、超长和表满。
- `vfs_register_file(name, size, inode, read, write, truncate)`：注册磁盘节点，
  `read/write` 都是 `(inode, offset, buf, len)` 回调，`truncate` 是
  `(inode, size)`；`write`/`truncate` 可为 0。
- `vfs_lookup(path)`：精确查找，返回节点或 `0`；`/motd` 和 `motd` 等价。
- `vfs_at(index)`：按槽取已用节点；`vfs_capacity()` 返回 22；
  `vfs_has_free_slot()` 供创建前检查是否有空槽。
- `vfs_unregister(path)`：清空匹配节点并使槽可复用；找到 0，找不到 -1。
- `vfs_rename(old_path, new_path)`：在原槽内改节点名，不新增或释放槽；旧节点
  不存在、新名字超长或新名已被其他节点占用返回 -1，同名返回 0。
- `vfs_read_node(node, offset, buf, len)`：统一按 offset 读取；ramfs 复制
  `.rodata`，磁盘节点调用回调。返回字节数或负错误。
- `vfs_write_node(node, offset, buf, len)`：先检查 `offset <= size` 且
  `len <= size-offset`，再调写回调；ramfs 无回调返回 -1。
- `vfs_append_node(node, buf, len)`：以 `node->size` 为 offset 调写回调；
  `vfs_truncate_node(node, size)`：只允许收缩；两者成功后由 syscall 调
  `vfs_set_size()`。
- `vfs_set_size(index, size)`：只更新带写回调的节点 size。

`struct vfs_node` 有 `name/data/size/inode/read/write/truncate/used`；没有
目录对象、权限和动态 inode。`ramfs_init()` 注册 15 个文件：`/motd`、`/README`、
`/hello.txt`、`/exec` 以及 `/sigtest`、`/pipetest`、`/suspendtest`、
`/sigwaittest`、`/restarttest`、`/altstacktest`、`/stopconttest`、`/pgrptest`、
`/unlinktest`、`/renametest`、`/jobctltest`。`fortunafs_mount("disk")` 把 FFS 根目录条目注册成
`/disk/<name>`；`SYS_VFS_CREATE` 成功后追加注册新节点，`SYS_VFS_REMOVE`
成功后注销节点，`SYS_VFS_RENAME` 成功后只改节点名。

## fd 接口

定义在 `src/kernel/fortuna/fd.h`：

- `fd_table_init(table)`：清空 8 槽，预置 `0=stdin`、`1=stdout`、`2=stderr` 三个 TTY fd。
- `fd_table_clone(dst, src)`：按字段复制 8 槽，`fork` 用；pipe 端点递增引用，
  VFS/TTY 的槽位和 offset 独立复制。
- `fd_table_close_all(table)`：释放所有槽；`SYS_EXIT` 和 `process_clear()` 用。
- `fd_open(table, path, flags)`：查 VFS 节点，分配最小空槽；RDONLY/WRONLY/RDWR
  分别设置 readable/writable，带写权限时节点必须有写回调。
- `fd_read(table, fd, buf, len)` / `fd_write(table, fd, buf, len)`：检查权限后读写，
  并推进 fd 的 offset；TTY fd 走 `tty_read_line` / `uart_putc`，pipe fd 走
  `pipe_read/pipe_write`，空/满返回 `PIPE_WOULD_BLOCK`。
- `fd_seek(table, fd, offset)`：只允许 VFS fd 且 `offset <= node->size`。
- `fd_pipe(table, fds)`：分配两个最小空槽作为读/写端，返回 0/-1。
- `fd_dup(table, fd)` / `fd_dup2(table, fd, newfd)`：复制端点，pipe 引用递增。
- `fd_close(table, fd)`：释放槽并递减 pipe 引用；重复关闭或关闭后读写返回 -1。

`struct fd_entry` 保存 `node/pipe/offset/used/type/readable/writable/side`，
类型是 `FREE/VFS/TTY/PIPE`；进程持有
`struct fd_table { struct fd_entry entries[FD_MAX]; }`。`fd_entry.append` 标记
append fd，`dup/dup2/fork` 克隆时一并复制。pipe 有读端/写端引用计数，
两端都关闭后对象回到空闲池。没有 `O_CREAT/O_TRUNC`；无读端写会
投递 `SIGPIPE`，进程若继续执行则返回 `EPIPE(-32)`（`FORTUNA_EPIPE`，与
Linux EPIPE 对齐）。
shell 的 `cmd > path` 用 `fd_dup(1)`、
`fd_open(...FD_WRONLY)`、`fd_dup2(fd,1)` 和恢复实现；`cmd < path` 用
`fd_dup(0)`、`fd_open(...FD_RDONLY)`、`fd_dup2(fd,0)` 和恢复实现；`cmd >> path`
用 `FD_WRONLY|FD_APPEND` 打开，`dup2` 后 fd1 仍保留 append 标志，内核
没有新增重定向 syscall。

## FortunaFS 接口

定义在 `src/kernel/fortuna/fortunafs.h`：

- `fortunafs_mount(prefix)`：读 sector 0 的 FFS1 superblock，校验 root inode
  和根目录，注册文件；返回文件数，失败返回负错误码。
- `fortunafs_create(path)`：只接受 `/disk/<name>` 或 `disk/<name>`，创建空
  文件并注册 VFS；返回 0 或负错误。
- `fortunafs_remove(path)`：只删除已挂载、可写的 `/disk/<name>` 普通文件；
  压缩 32 B 根目录项、清零目标 inode 并注销 VFS，返回 0 或负错误。
- `fortunafs_rename(old_path, new_path)`：只改同层 `/disk/<name>` 的目录项
  名称，要求目标不存在、同名 no-op；不改 inode、数据块、根目录大小或 inode 表。
- 磁盘节点读回调按 512 字节块、4 个直接块指针读取；写回调支持已有 size 内
  覆盖和 `offset == size` 的追加/扩展；截断回调只允许收缩。

FFS1 格式：sector 0 superblock，sector 1 是 16 个 32 字节 inode，sector 2
是根目录块，sector 3 起是文件数据。单文件最多 2 KiB；块分配靠扫描所有 inode
的直接块引用，没有块位图；根目录最多 16 项。删除只压缩目录项并清零 inode，
根目录 inode 不回收；重命名只改目录项名称。没有嵌套目录、权限、fsck 和事务
回滚。`mkffs.c` 是 host 端镜像生成器。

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

## F001/F002.1/F002.2/F003.1 进程接口

定义在 `src/kernel/fortuna/process.h`，已链接进内核：

`process_system_init()`、`process_alloc()`、`process_release()`、`process_find()`、
`process_at()`、`process_capacity()`、`process_count()`、`process_current()`、
`process_set_current()`、`process_set_state()`、`process_current_set_state()`、
`process_state_name()`、`process_bind_thread()`。

`process_alloc()` 初始化独立 fd 表，`process_bind_thread(p, t)` 建立线程绑定；
`t=0` 是解绑，ZOMBIE 进程允许解绑。进程状态数值为 0 UNUSED、1 NEW、
2 READY、3 RUNNING、4 BLOCKED、5 ZOMBIE、6 STOPPED；F003.14 允许
READY/RUNNING/BLOCKED -> STOPPED、STOPPED -> READY/ZOMBIE，不允许
STOPPED -> RUNNING。`process_release()` 拒绝释放仍绑定线程的
进程。`process_set_parent(child, parent)` 只在 child 为 NEW 时建立父子指针；
`process_set_exit_code(p, code)` 保存退出码。`struct process` 还保存
`pgid/sid/exit_code/parent/vm/waiting_child`，`process_clear()` 全部清零。
`process_getpgid()/getsid()/setpgid()/setsid()`、`process_group_exists()`、
`process_session_exists()` 和 `process_signal_can_send_group()` 提供 F003.15
的组/会话查询、修改与组权限；组和会话没有独立对象，靠扫描进程表判断存在。
`sched_switch()` 切到带进程的线程时同步 current process，切到 idle 时清空；
切页表也在同一处 `vm_space_activate()`。F002.2 的 `sched.c` 在线程状态切换点
同步进程状态；`process->blocks` 在进入 BLOCKED 时递增。`SYS_FORK` 分配子进程、
克隆 vm 和 fd 表、创建子线程；`SYS_WAIT` 回收子线程、vm 和 PCB。

这些接口都是内核内部契约，不对外暴露。
