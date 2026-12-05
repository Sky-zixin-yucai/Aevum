# Fortuna 设计

Fortuna 的目标是一个能在 RISC-V 上从零启动、再演进到 U-mode 用户进程和文件系统的内核。
当前完成 P2.2.2 + P4.4 + P5.0 + F002.1 + F002.2 + F003.1 + F003.2 + F003.3 + F003.4 + F003.5 + F003.6 + F003.7 + F003.8 + F003.9 + F003.10 + F003.11 + F003.12 + F003.13 + F003.14 + F003.15 + F003.16 + F003.17 + F003.18 + F003.19 + F003.20：shell 在 U-mode，补了
`SYS_READ`、VFS syscall、最小用户库和 `SYS_EXEC`；`exec` 从 VFS 装入第二个 U-mode 程序。
P4.1 在 `drivers/virtio_blk.c` 接通 QEMU virtio-blk MMIO，能按扇区读盘；
P4.2 在 `fortunafs.c` 上实现 FortunaFS v1，挂到 `/disk`；
P4.3 增加单扇区写、8 槽写穿块缓存和既有文件覆盖写；
P4.4 增加创建空文件、追加/扩展、截断，以及 inode 和根目录回写；
P5.0 增加 8 槽 fd 表和 `open/read/write/close`，`cat`/`write` 改为 fd 路径；
F002.1 把 fd 表搬进进程描述符，shell 绑定 PID 1，调度切换同步 current process；
F002.2 在调度器的线程状态切换点同步进程状态，并记录进入 BLOCKED 的次数；
F003.1 给每个进程一份独立 Sv32 页表和用户页帧，接通 `fork`/`wait`、子进程回收
和每线程内核 trap 栈；F003.2 增加匿名 pipe、`dup/dup2`、一段管道和输出重定向；
F003.3 增加每进程 pending 位图、`kill` 默认终止和 SIGCHLD，用户代码扩到四页；
F003.4 增加父进程退出时的直接子进程 reparent、`SYS_PROC_PPID` 和 shell `ppid/orphan`；
F003.5 增加最小用户信号 handler、`SYS_SIGACTION/SYS_SIGRETURN` 和 `/sigtest`；
F003.6 增加每进程信号屏蔽字、`SIG_IGN` 和 `SYS_SIGPROCMASK`；
F003.7 增加无读端 pipe 的 `SIGPIPE` 投递和 `/pipetest`；
F003.8 增加 `SYS_SIGSUSPEND`、旧掩码恢复和 `/suspendtest`。
F003.9 增加 `SYS_SIGPENDING`、blocked pending 查询和 `/sigtest` 的 `pending PASS`。
F003.10 增加 `SYS_SIGWAIT`、原子取走 blocked pending 和 `/sigwaittest`；
F003.11 让 `SIG_IGN` 在信号生成时丢弃并清理已 pending 的同号信号；F003.12
增加 `EINTR(-3)` 与逐信号 `SA_RESTART`，阻塞调用可被打断，`sigreturn` 决定
返回还是重执行原 `ecall`；F003.13 增加 `SYS_SIGALTSTACK` 与 `SA_ONSTACK`，
handler 可在用户栈页内的备用栈上运行；F003.14 增加 `SIGSTOP/SIGCONT` 和
STOPPED，冻结只改进程/线程状态，恢复重新竞争 CPU；F003.15 增加 `pgid/sid`、
四个进程组/会话 syscall 和 `kill` 的 0/负 PID 组寻址；F003.16 增加 shell
`cmd < path` 的 fd0 文件重定向；F003.17 把无读端 pipe 写的公开错误码定为
`EPIPE(-32)`；F003.18 增加 `>>` 追加重定向和 `FD_APPEND`；F003.19 增加
`SYS_VFS_REMOVE` 的普通文件删除；F003.20 增加 `SYS_VFS_RENAME` 的同层重命名；
F003.21 增加控制终端会话、前台进程组和 `SYS_TCGETPGRP/SYS_TCSETPGRP`；
F003.22 修复 U-mode trap 栈顶漂移；F003.23 把用户页错误转成 `SIGSEGV`；
F003.24 增加用户栈 guard page；F003.25 增加 TTY 前后台停止信号；
F003.26 把用户代码从四页扩到五页，guard 和栈各上移一页。

## P2.2.2 边界

P2.2.2 做五件事：

- `user/shell.c` 是 U-mode shell，链接在 `0x81000000`，不链接 libc。
- `user/lib.h` 是 header-only 用户库，只有 syscall 包装。
- `SYS_READ` 阻塞读终端；`SYS_WRITE` 输出；`SYS_EXIT` 退出。
- `SYS_EXEC` 接受 `FEXE` + 平铺 RV32 正文，装入用户代码页并重设 trap frame。
- 第二个用户程序 `user/exec.c` 链接在 `0x81000004`，编译成二进制后嵌进 ramfs。

P2.2.2 不做：

- ELF 加载器、参数/环境、`fork`、`wait`、文件描述符。
- 重定向、管道、信号、作业控制。
- 独立内核 trap 栈；U-mode trap frame 仍在用户栈。
- P2.2.2 当时不做 virtio-blk 持久文件系统和可写 VFS；只读 FFS1 在 P4.2 接入，
  覆盖写在 P4.3 补上，创建/扩展/截断在 P4.4 补上。

## U-mode shell 与用户库

- 编译 `user/shell.c`，用 `llvm-objcopy` 把 `.text/.rodata` 改名为
  `.user.text/.user.rodata`，链接到 `.user` 段 `0x81000000`。
- 用户代码占 `0x81000000..0x81004fff` 五个 4 KiB 页；guard
  `0x81005000..0x81005fff` 不映射；用户栈 `0x81006000..0x81006fff`，4 KiB。
- `user/lib.h` 提供 `syscall3/syscall4`、`user_write/user_puts/user_read/user_exit/user_exec` 等最小包装。
- shell 只使用栈上 `line[128]`、`name[24]`、`buf[128]`。
- 命令：`help/echo/uptime/ps/pid/fork/spawn/jobs/fg/bg/kill/wait/sig/ppid/orphan/sink/ls/cat/write/cache/touch/append/truncate/exec/clear`，
  另有 `a | sink`、`cmd > path` 和 `cmd < path` 三种行内语法。

## 阻塞 read

`SYS_READ` 调 `tty_read_line()`：

- 队列有行：复制到用户缓冲，返回长度。
- 队列空：当前线程 `BLOCKED`，`thread_sleep(1)`，每 10 ms 轮询。
- Ctrl-C：返回 `-1`，shell 重新打印提示符。

`thread_sleep()` 在 `wait_interrupt()` 中重新打开 `sstatus.SIE`。trap 入口默认
关闭 SIE，如果不打开，`wfi` 等不到定时器和 UART，shell 会永久卡住。
阻塞期间调度器可切到 idle；定时器或 UART 到达后，用户线程恢复并继续原 syscall。
这条路径仍把内核 C 栈放在用户栈上，是 P2.2.2 的临时边界，后续换独立内核 trap 栈。

## exec

`user/exec.c` 用 `user.ld` 链接到 `0x81000004`，`user_entry` 放在 `.user_entry`
第一段。构建时：

1. 链接成 `exec.elf`，入口 `0x81000004`。
2. `llvm-objcopy -O binary` 得到正文。
3. 前面加 4 字节 `FEXE` 头。
4. `xxd -i` 生成 C 数组，编进内核 `.rodata`，由 `ramfs_init()` 注册为 `/exec`。

`SYS_EXEC`：

- 校验路径和 `FEXE` 头；失败返回 -1。
- 文件必须不大于 4 KiB，正文只装入用户代码第一页。
- `vm_space_code_writable()` 把当前进程第一页代码临时设为 U|RW，清页并把正文
  拷到 `0x81000004`。
- `vm_space_code_executable()` 恢复 U|RX，执行 `sfence.vma` 和 `fence.i`。
- 清零 trap frame 的通用寄存器，保留 `x2=0x81007000` 作为新用户栈顶，
  `sepc=0x81000004`，`sstatus=SPIE|SUM`。
- `sret` 到新程序；成功不返回。第二个程序调用 `SYS_EXIT`，之后只剩 idle。

这是最小加载器，不是 POSIX ELF `execve`：没有 argv/envp，没有新地址空间，
没有 shell 重新拉起。

## 每进程地址空间与 fork/wait（F003.1）

`vm.c` 从单一内核根表扩展为 16 份 `struct vm_space`，按进程槽静态分配：

- 公共内核根表 `kernel_pt` 只映射 PLIC `0x0c000000`、UART `0x10000000`、
  内核 `0x80000000` 起 4 MiB 大页，以及 `0x81000000` 的引导镜像大页。
- 每份进程根表另有 `space_roots[slot][1024]`、二级表 `space_l1[slot][1024]`，
  以及五页代码 `space_code[slot][0x5000]` 和一页栈 `space_stack[slot][4096]`。
- 二级表第 0..4 项：`0x81000000..0x81004fff` 五页代码 U|RX；第 5 项
  `0x81005000` 保持 0，作为 guard；第 6 项 `0x81006000` 栈 U|RW；不同进程的
  相同 VA 指向不同物理页。
- `vm_space_create_image()` 按槽清页、复制 shell 镜像并建表；
  `vm_space_clone()` 深拷贝父进程六页，给子进程建新根表和二级表；
  `vm_space_activate()` 切换 `satp`，无进程时回内核根表。
- `vm_space_code_writable/executable()` 只改当前进程第一页代码的 PTE，
  `SYS_EXEC` 不再需要全局单页表。

调度器给每个线程 4 KiB 内核栈（`stacks[8][4096]`）。`trap.S` 用 `sscratch`
保存当前 U 线程的内核栈顶：U-mode 陷入时换到内核栈，S-mode 嵌套陷入继续用
当前内核 sp；帧里 `regs[1]` 保存陷入前的实际 sp，`pad[1]` 保存该线程内核栈顶。
`thread_create_user()` 和 `thread_fork_user()` 把 trap frame 放在内核栈顶，
不再写用户栈。

`SYS_FORK`（26）：

1. `process_alloc()` 分配子 PCB，`process_set_parent()` 记录父指针。
2. `vm_space_clone()` 深拷贝父进程代码五页和栈一页。
3. `fd_table_clone()` 按字段复制 8 槽 fd 表；子进程的 offset 和槽位独立。
4. `thread_fork_user()` 在子线程内核栈上复制父 trap frame，`a0=0`，
   `sepc` 指向父进程 `ecall` 之后，子进程从 `fork` 返回 0。
5. 父进程 trap frame 的 `a0` 写子 PID。

`SYS_WAIT`（27，`a0=pid`、`a1=code_ptr`）：

- `pid=0` 表示任意子进程；`child_find()` 优先返回已经 ZOMBIE 的子进程。
- 有 ZOMBIE 子进程时，先解绑并释放线程槽，再释放 vm space 和 PCB，
  把退出码写到用户 `code_ptr`，返回子 PID。
- 没有可回收子进程时，父进程置 `waiting_child=1` 并 `thread_sleep()`；
  子进程 `SYS_EXIT` 保存退出码，发现父进程在等待就 `sched_wake_process()`。
- 子进程线程槽、页表和 PCB 都在 `wait` 里回收；`ps` 不再显示已回收的子进程。

边界：`fork` 是深拷贝，不是 COW；用户地址空间固定为五页代码加一页栈，没有
堆、按需分页和页错误处理；线程槽 8 个、进程/地址空间 16 个。F003.1 当时没有
reparent，F003.4 已把父进程退出后的直接子进程收养到 PID 1；ZOMBIE 仍要父进程
或收养者 `wait` 才回收。

## 匿名 pipe 与重定向（F003.2）

`pipe.c` 是 4 个静态 pipe 对象，每个 64 B 环形缓冲：

- `pipe_alloc()` 找空槽并清 `head/tail/count/readers/writers`；
- `pipe_acquire(p, side)`/`pipe_release(p, side)` 按读端或写端引用计数，
  两端都归零时清对象；
- `pipe_read()` 无数据且仍有写端返回 `PIPE_WOULD_BLOCK`，写端全关返回 0；
- `pipe_write()` 读端全关返回 -1，缓冲区满返回 `PIPE_WOULD_BLOCK`，
  否则写部分数据并返回实际字节数。

`fd.h` 的 fd 端点增加 `struct pipe *pipe` 和 `side`。`fd_pipe()` 在同一张
8 槽表里分配两个最小空槽，分别作为读端和写端；`fd_dup()/fd_dup2()` 复制
端点时递增引用；`fd_table_clone()` 给 fork 子进程复制端点时也递增引用。
`SYS_CLOSE` 释放端点，`SYS_EXIT` 在进入 ZOMBIE 前调用
`fd_table_close_all()`，避免子进程的 pipe 写端拖到父进程 `wait` 才关闭。
`process_clear()` 也会释放残留端点。`SYS_PIPE_COUNT` 暴露存活 pipe 数，
`cache` 的 `pipes` 用来确认对象归零。

syscall 层把 `PIPE_WOULD_BLOCK` 包装成 10 ms 睡眠重试：
`SYS_FD_READ/WRITE` 在 pipe 空或满时 `thread_sleep(1)`，不把 -2 返回给用户。
这和 TTY 轮询一致，没有 pipe 专用等待队列；无读端写入在 F003.7 补了
`SIGPIPE`。

shell 的 `|` 只支持一段：

1. `SYS_PIPE` 得到读/写 fd，`SYS_FORK` 建子进程。
2. 子进程关闭读端，`SYS_DUP2(write, 1)`，关闭原写 fd，执行左侧内建命令，
   输出走 fd1，`SYS_EXIT` 关闭整个 fd 表。
3. 父进程 `SYS_DUP(0)` 保存 stdin，关闭写端，`SYS_DUP2(read, 0)`，
   执行右侧 `sink` 读到 EOF，恢复 stdin，再 `SYS_WAIT` 子进程。
4. 右侧固定为 `sink`；其他命令不保证读 fd0，会死锁，因此在 shell 层拒绝。

输出重定向 `cmd > path`：

1. `SYS_DUP(1)` 保存 stdout；`SYS_OPEN(path, WRONLY)` 打开已有可写文件。
2. `SYS_DUP2(file, 1)`，关闭原 file fd，执行命令。
3. `SYS_DUP2(saved, 1)` 恢复 stdout，关闭 saved。
4. 不 truncate 目标文件，旧尾部保留；F003.16 当时不支持 `>>`、引号和转义，
   F003.18 已补 `>>`。

输入重定向 `cmd < path`：

1. `SYS_DUP(0)` 保存 stdin；`SYS_OPEN(path, RDONLY)` 打开已有可读文件。
2. `SYS_DUP2(file, 0)`，关闭原 file fd，执行命令。
3. `SYS_DUP2(saved, 0)` 恢复终端 stdin，关闭 saved。
4. `sink` 从 fd0 读到 EOF，因此 `sink < /README` 不需要路径参数；打开失败
   打印 `redirect: not readable: <path>`，不会继续执行命令。

## 信号 pending 与默认终止（F003.3）

F003.3 只做“有信号、能打断阻塞、默认动作终止”，不做用户 handler：

- `struct process` 增加 `pending` 位图（bit `sig-1`）和 `last_sig`。
  `process_signal_send()` 只允许 1..31，置位并更新 `last_sig`；
  `process_signal_next()` 取最低位并清掉。
- `SYS_KILL(pid, sig)`：`pid>0` 的目标必须是发送者自己或直接子进程；
  `pid==0` 是当前组，`pid<0` 是组 `-pid`（F003.15）；组权限只要求同会话。
  `sig=0` 在同一寻址范围探活。目标 UNUSED/ZOMBIE 拒绝。F003.14 起 19（SIGSTOP）不再拒绝：
  立即冻结目标为 STOPPED、清 pending 的 SIGSTOP 位并让调度器切走；18（SIGCONT）
  把 STOPPED 放回 READY 后投递，9（SIGKILL）先解冻再投递。其他信号在目标
  BLOCKED 时 `sched_wake_process()`，让 `SYS_SLEEP` 提前返回。
- `trap.c` 在每次准备 `sret` 回 U-mode 前检查 `pending`（S 态嵌套返回不检查）。
  SIGCHLD 直接丢弃；SIGSTOP 兜底冻结；SIGCONT 有 handler 时投递，DFL/IGN
  直接忽略；其他信号按默认动作终止：`exit_code = 0x80000000 | sig`，
  关闭 fd 表，给父进程置 SIGCHLD，`sched_exit_current()` 后由调度器切走。
- `SYS_EXIT` 正常退出也会给父进程置 SIGCHLD，仅当父进程 `waiting_child`
  时唤醒；`SYS_WAIT` 回收后清除父进程的 SIGCHLD pending。
- `SYS_SLEEP(ticks)` 直接用 `thread_sleep()`；上限 1,000,000 ticks，避免
  加法溢出。进入睡眠前检查 pending，已有 SIGCHLD 之外的信号则立即返回，
  避免信号与 sleep 之间的 lost wake；信号终止仍发生在 syscall 返回 U-mode 时。
- shell 的 `spawn/kill/wait/sig` 是验收夹具：child 分段睡 1200 tick，
  父进程发 SIGTERM/SIGINT，`ps` 看到 BLOCKED→ZOMBIE，`wait` 解码退出码，
  `sig` 看 pending 和 last。F003.27 起 `spawn` 还会给 child 自建进程组并
  登记到 4 槽作业表。

## 进程家族树与孤儿收养（F003.4）

F003.4 把父进程退出后的子进程收口到 PID 1：

- `FORTUNA_INIT_PID=1u`，shell 是固定 init。`process_reparent_children(parent,
  new_parent)` 只移动 `parent` 的直接子进程，孙进程保持原父；返回移动数量，
  `new_parent==parent` 或无效参数返回 -1。`process_reparent_orphans(parent)`
  选 PID 1 作为新父；若 PID 1 不存在、就是退出者本身或已 ZOMBIE，则新父置 0。
- `SYS_EXIT` 和信号默认终止路径都在释放进程前调用
  `process_reparent_orphans(p)`，因此父进程正常退出和被 `kill` 终止都会
  留下可被 shell `wait` 的孤儿。
- `process_parent_pid(p)` 返回父 PID；无父、父槽已 UNUSED 或 `p` 无效时返回
  0。`SYS_PROC_PPID=36` 的 `a0` 是线程槽，返回该槽绑定进程的父 PID，供
  shell 的 `ppid/orphan` 扫描。
- `SYS_WAIT` 的睡眠改为 1 tick 重查：子进程可能在父进程置 `waiting_child`
  之后、真正 BLOCKED 之前退出，原来的无限睡眠会丢唤醒；1 tick 让这个窄
  窗口自动恢复，事件唤醒仍立即生效。
- shell 新增 `ppid [pid]` 和 `orphan [child-sig]`。`orphan` 用匿名 pipe 同步：
  子进程 fork 出孙进程并写 pipe；父进程等到同步字节后再决定正常 `exit(0)`
  或 `kill(child, sig)`。父进程 `wait` 掉子进程后按 `ppid==1` 找到被收养的
  孙进程，发 SIGINT 并 `wait`，打印 `code 2147483650 sig 2`。

F003.4 边界：收养只移动直接子进程，不做进程组/会话；`kill` 仍只允许自己或直接
子进程，所以 shell 能操作被收养的孙进程，但祖先进程不能反向发信号。
`SYS_PROC_PPID` 没有父 PID 缓存，每次由 PCB 的 `parent` 指针现算。用户信号
handler 由 F003.5 补上。

## 用户信号 handler（F003.5）

F003.5 补最小用户态信号处理路径：进程注册 handler，内核在返回 U-mode 前
把上下文压到用户栈，跳到 handler；handler 调 `sigreturn` 恢复。

- 每进程 `sig_handler[32]` 按信号号存用户 handler，0 表示 `SIG_DFL`；
  `in_handler` 是单层“正在 handler”标志。`sigaction` 只接受 1..31 中除
  `SIGKILL(9)`、`SIGSTOP(19)` 之外的信号；handler 非 0 时必须在用户代码
  `0x81000000..0x81004fff` 内且 2 B 对齐。
- `SYS_SIGACTION=37`：`a0=sig`、`a1=handler`。`SYS_SIGRETURN=38`：
  `a0=signal_frame`。dispatch 在返回 U-mode 前处理 `kill` 置位的 pending。
- `struct signal_frame` 为 `magic + regs[31] + sepc + sstatus + restart_pc +
  restart_a0 + flags`，F003.12 起共 148 B；
  `regs[0..30]` 对应 x1..x31，`regs[1]` 是原 sp。帧放普通用户栈或备用栈，
  地址按 16 B 向下对齐。进入 handler 时 `a0=sig`、`a1=帧指针`、`sp=帧`、
  `sepc=handler`，并强制 `sstatus=SPIE|SUM`；handler 通过
  `user_sigreturn(frame)` 返回。
- `sigreturn` 校验帧指针在用户栈 `0x81006000..0x81006fff`、4 B 对齐、magic
  正确；保存的 `sepc` 在用户代码页且 2 B 对齐，保存的 sp 在用户栈范围。
  恢复时重新置 `sstatus=SPIE|SUM`，不直接信任用户帧里的 sstatus。
- `in_handler` 非 0 时，除 `SIGKILL` 外不再投递新信号，pending 留到
  `sigreturn` 后下一次返回 U-mode；`SIGKILL` 优先于其他 pending 信号，
  永远走默认终止。没有 handler 的信号仍走 F003.3 的默认终止路径：reparent、
  关闭 fd、通知父进程。
- `fork` 复制 handler 表，子进程 `in_handler=0`；`exec` 成功后清空 handler
  表并清 `in_handler`，pending 不清。`SYS_SLEEP` 只有没有 SIGCHLD handler
  时才在入口排除 SIGCHLD。
- `user/sigtest.c` 通过 `/sigtest` 独立装入，覆盖：`SIGKILL` 不能注册、
  非法信号/非法 `sigreturn`、SIGINT handler 内再次 `kill` 触发延迟投递、
  `sigreturn` 恢复、SIGCHLD handler 在 `fork` 子进程退出后投递。QEMU 输出
  `PASS calls 2 pending 0` 和 `SIGCHLD PASS calls 1`。

F003.5 当时的边界是：没有屏蔽字、`SIG_IGN`、`SA_RESTART`、备用信号栈、
嵌套异步抢占和 `SIGPIPE`；`SIGSTOP` 只拒绝注册，不实现 stop/continue；
handler 内 `fork/exec` 的 frame 关系没有专门建模。handler 必须显式
`sigreturn`，直接 `ret` 会返回 0。F003.6 已补上屏蔽字和 `SIG_IGN`，F003.7
补上无读端 pipe 的 `SIGPIPE`。

## 信号屏蔽字与 SIG_IGN（F003.6）

F003.6 给每进程增加 `sig_blocked` 位图，并让 `SIG_IGN` 成为可注册动作。
目标是“能屏蔽、能忽略、解除屏蔽后投递”，不是完整 POSIX 信号栈。

- `struct process` 增加 `sig_blocked`，bit `sig-1` 对应 1..31 号信号。
  `process_alloc`/`process_clear` 清零；`fork` 通过 `process_signal_inherit`
  复制父进程的 handler 表和 `sig_blocked`；`exec` 只清 handler 表，保留
  `sig_blocked`，与 POSIX 的 exec 保留屏蔽字一致。
- `FORTUNA_SIG_IGN=1`。`sigaction` 接受 `SIG_DFL(0)`、`SIG_IGN(1)`，其他
  非零 handler 仍必须在用户代码页且 2 B 对齐；`SIGKILL/SIGSTOP` 继续拒绝
  注册。注册本身不改变 pending 位；投递时清掉该信号并继续处理下一条。
- `SYS_SIGPROCMASK=39`：`a0=how`（`SIG_BLOCK=0`、`SIG_UNBLOCK=1`、
  `SIG_SETMASK=2`）、`a1=mask`、`a2=oldp`。`oldp=0` 表示不取旧掩码；
  非 0 时必须指向用户栈上的 4 B 可写地址。成功返回 0，`oldp` 写旧掩码；
  非法 `how`、越界指针或无效进程返回 -1。掩码只保留 1..31 的位，
  `SIGKILL/SIGSTOP` 位在 `BLOCK/SETMASK` 时被强制清掉，不能真正屏蔽。
- 投递入口改用 `process_signal_peek_unblocked()`：SIGKILL 仍优先；其他
  pending 信号中跳过 `sig_blocked` 置位的号，选最低可投递号。被屏蔽的
  信号留在 pending 里，解除屏蔽后下一次返回 U-mode 再投递。
- `SIGCHLD` 在 `SIG_DFL` 或 `SIG_IGN` 下都直接丢弃；有真实 handler 时仍
  投递。`SYS_SLEEP` 进入阻塞前用 `pending & ~sig_blocked` 判断，且在没有
  SIGCHLD handler 或 handler 为 `SIG_IGN` 时排除 SIGCHLD，避免被忽略的
  SIGCHLD 提前打断睡眠。
- `user/sigtest.c` 增加两段：先注册 `SIGTERM(SIG_IGN)` 并给自己发送，
  确认不终止且 `pending 0`；再注册 SIGINT handler、`SIG_BLOCK` 屏蔽 SIGINT、
  `kill(self, SIGINT)`，确认 handler 未运行且 pending 只有 SIGINT 位，
  `SIG_UNBLOCK` 后 handler 运行并清空 pending。输出
  `ignore`、`blocked`、`block handler`、`mask PASS`。

F003.6 边界：`in_handler` 仍延迟所有非 SIGKILL 信号，不是自动屏蔽当前
信号；没有 `SA_RESTART`、备用信号栈、嵌套异步抢占和 `SIGSTOP/SIGCONT`；
`sigpending`、`sigsuspend`、`sigwait` 后来分别由 F003.9、F003.8、F003.10 补上，
`SA_RESTART` 由 F003.12 补上。

## SIGPIPE 与无读端管道（F003.7/F003.17）

F003.7 只补“向没有读端的匿名 pipe 写入”这一条信号路径。目标不是完整
POSIX `EPIPE`/`SIGPIPE` 语义，而是让写端在读者全部关闭后收到可观测的
`SIGPIPE(13)`，默认终止，`SIG_IGN` 或屏蔽时写返回 `EPIPE(-32)`。

- `pipe.h` 增加 `PIPE_NO_READER`；F003.17 把该值定为公开 `EPIPE(-32)`。
  `pipe_write` 在 `readers==0` 时返回该码，`fd_write` 原样透传。
- `sys_fd_write` 看到 `PIPE_NO_READER` 后调用
  `process_signal_send(process_current(), FORTUNA_SIGPIPE)`，然后把 -32 返回用户。
  `SIGPIPE` 仍走既有统一投递路径：默认动作终止，退出码
  `0x8000000d`；F003.7 时 `SIG_IGN` 在返回 U-mode 时清 pending，F003.11 已改成
  信号生成时丢弃；有 handler 时在返回
  U-mode 时进入 handler；被 `sig_blocked` 屏蔽时留在 pending，解除后再终止
  或投递。
- 写端阻塞在满 pipe 时，`sys_fd_write` 每 10 ms 重试；读者关闭后下一次
  `pipe_write` 先看到 `readers==0`，返回 `PIPE_NO_READER`，不会先报
  `PIPE_WOULD_BLOCK`。
- `sigtest.c` 保持 F003.5/F003.6 覆盖，不再追加 SIGPIPE 代码，避免超过
  `SYS_EXEC` 的 4092 B 正文上限。新增 `user/pipetest.c`：先在父进程把
  `SIGPIPE` 设为 `SIG_IGN`，关闭读端后写，确认返回 `EPIPE(-32)` 且 pending 为 0；
  再 `fork` 子进程，子进程关闭读端、把 `SIGPIPE` 设为 `SIG_DFL` 后写，
  父进程关闭两端并 `wait`，确认退出码 `0x8000000d`。输出
  `pipetest: ignore EPIPE` 和 `pipetest: default`。
- `ramfs` 注册 `/pipetest`；Makefile 像 `/sigtest` 一样生成 `FEXE + body`
  的 blob。

F003.7 边界：当时没有 `EPIPE` 返回码、`SA_RESTART`、非 pipe fd 的 `SIGPIPE`、
部分写后的补发、`SIGPIPE` 的 `sigpending` 查询或 `sigsuspend`。写端只按
10 ms 轮询发现读者关闭，没有专门的等待队列唤醒。F003.8 补了最小
`sigsuspend`，F003.9 补了 blocked pending 查询，F003.10 补了 `sigwait`，
F003.17 补了 `EPIPE(-32)`。

## 原子等待与旧掩码恢复（F003.8）

F003.8 的目标是让进程能在“临时换一组屏蔽字”的窗口里等待信号，而不是先
`sigprocmask` 再 `sleep` 造成的丢唤醒窗口。F003.8 当时不引入
`sigpending/sigwait`、`SA_RESTART` 或备用信号栈；`sigpending` 由 F003.9
单独补成只读查询。

- `syscall.h`/`user/lib.h` 增加 `SYS_SIGSUSPEND=40` 和
  `user_sigsuspend(mask)`；不新增进程字段。
- `sys_sigsuspend` 先保存旧掩码，调用 `process_signal_mask_set(SIG_SETMASK)`
  替换 `mask`（同样清掉 SIGKILL/SIGSTOP 位），然后每 tick 检查
  `pending & ~sig_blocked`。
- 检查函数会遍历所有未屏蔽 pending：`SIG_IGN` 和默认忽略的 SIGCHLD 先
  `process_signal_clear` 再继续，避免它们结束等待或留下空转；F003.11 后
  ignored 信号在生成时就不会进入 pending。真实 handler、
  默认终止和 SIGKILL 都算可投递。
- 发现可投递信号后恢复旧掩码并返回 -1；信号不在这里消费，仍由返回
  U-mode 的统一投递路径处理。handler 运行完 `sigreturn` 后回到
  `SIGSUSPEND` 的下一条用户指令，`a0=-1`；默认动作则直接终止。
- 等待用 `thread_sleep(1)` 轮询，和 TTY/pipe 的 10 ms 轮询一致；没有专用
  等待队列。`/suspendtest` 由父进程给子进程发 SIGTERM/SIGINT，子进程
  验证 SIG_IGN 不打断、SIGINT handler 计数为 1、旧掩码恢复。

F003.8 边界：没有 `sigpending`（POSIX 只返回被屏蔽的 pending 集合）、
`SA_RESTART`、EINTR、备用信号栈、超时或错误码；`SIGSUSPEND`
总是返回 -1（无效进程除外）。blocked pending 查询由 F003.9 补上，
等待并取走由 F003.10 补上。

## blocked pending 查询（F003.9）

F003.9 只补“查询哪些被屏蔽的信号已经 pending”，不等待、不消费，也不
引入 `sigwait` 或新的进程字段。

- `syscall.h`/`user/lib.h` 增加 `SYS_SIGPENDING=41` 和
  `user_sigpending(u32 *set)`，`a0` 是用户栈上的 4 B 可写指针。
- `sys_sigpending` 检查当前进程、非空指针和 `user_stack_range_ok`，把
  `process_signal_pending(p) & process_signal_mask(p)` 写入 `*set`，成功 0；
  无效进程、空指针或越界指针返回 -1。
- 查询是只读快照，不消费 pending；`SIG_IGN` 已在 F003.11 的信号生成时
  丢弃，不会以 blocked ignored pending 的形式出现。
- `SIGKILL/SIGSTOP` 不能进入屏蔽字，所以不会出现在结果里。查询不改变
  调度状态，真实等待仍走 `SIGSUSPEND`。
- `/sigtest` 在 SIGINT block 阶段增加 `pending PASS`：先验证空指针返回 -1，
  再验证屏蔽字的 SIGINT 位与 `SIG_PENDING` 一致。

F003.9 边界：没有“等待并原子取走集合中信号”、没有 `SA_RESTART`、EINTR、
备用信号栈、超时或 errno；只允许用户栈上的输出指针。等待并取走由
F003.10 的 `sigwait` 补上。

## 等待并取走 blocked pending（F003.10）

F003.10 补最小 `sigwait`：等待集合里已经 blocked 的 pending 信号，取走一个，
不改变屏蔽字，也不运行 handler。

- `syscall.h`/`user/lib.h` 增加 `SYS_SIGWAIT=42` 和
  `user_sigwait(u32 set, u32 *sig)`；`a0=set`，`a1=用户栈上的 4 B 输出指针`。
- `set` 必须非空，且 `(set & ~sig_blocked) == 0`。如果集合里有未屏蔽信号，
  直接返回 -1，避免把本该投递给 handler 的信号从投递路径偷走。POSIX 的
  `sigwait` 要求这些信号先被屏蔽，这里把这个前提做成显式检查。
- `sig` 必须非零并落在用户栈 `0x81006000..0x81006fff` 的 4 B 范围内；
  空指针、越界指针、无效进程返回 -1。
- `process_signal_take(p, set)` 只扫描 `pending & set`，取最低信号号，清对应
  pending 位并更新 `last_sig`；其他 pending 位不动。内核单核，检查与清除
  之间没有进程切换，所以这是一次原子取走。
- 等待循环先 `process_signal_take`，没有命中就调用 `signal_wakeup_pending`
  检查其他可投递信号；如果有未屏蔽、非 ignored 的信号（含 SIGKILL），
  返回 -1，让返回 U-mode 的统一投递路径处理。否则 `thread_sleep(1)` 轮询，
  和 TTY/pipe/`SIGSUSPEND` 一致，没有专用等待队列。
- 成功时把信号号写到 `*sig` 并返回 0；`sig_blocked` 不变，handler 不运行，
  信号不会在 `sigreturn` 后再次出现。
- `/sigwaittest` 分两段：父进程睡 20 tick 后给子进程发 SIGINT，子进程在
  `sigwait` 中等到并取走；随后子进程给自己发 SIGINT，验证已有 pending 的
  立即取走。两段都确认 pending 清零、`last SIGINT`、handler 未运行；
  最后用 `SIG_BLOCK, mask=0, &old` 读回屏蔽字，确认仍是原来的 SIGINT 位。

F003.10 边界：没有 `sigwaitinfo`、超时、`errno`、`SA_RESTART`、EINTR、
备用信号栈、信号队列或实时信号；标准信号仍只有 32 位 pending，重复发送
只保留一位。`set` 未屏蔽时直接拒绝，不模拟 POSIX 的“未定义行为”。
F003.10 时 ignored pending 可能被 `sigwait` 取走；F003.11 把 `SIG_IGN` 丢弃
前移到信号生成时并清理已 pending 的同号信号，这个偏差已消除。

## 忽略信号的生成期丢弃（F003.11）

F003.11 不加 syscall，只收紧 `SIG_IGN` 的 pending 语义。目标是让 F003.9 的
blocked pending 查询和 F003.10 的 `sigwait` 不再看到或取走“已被忽略”的信号。

- `process_signal_send()` 先检查目标进程该信号的 handler。若为 `SIG_IGN`，
  清掉同号 pending、记录 `last_sig` 后返回 0；不置 pending，也不唤醒等待者。
  这样 `SIGPIPE`、`SYS_KILL` 和 SIGCHLD 的发送路径都统一遵守忽略语义。
- `process_sigaction()` 在把某信号改成 `SIG_IGN` 时清掉该信号已有 pending，
  覆盖“先 pending、后改成忽略”的顺序。改成 `SIG_DFL` 或真实 handler 不清理。
- `SIG_LAST` 仍记录最近一次发送，因此 `sigtest` 的忽略段行为不变；变化只
  在 pending：ignored 信号不再留下位，blocked 时也一样。
- `/pipetest` 的忽略段先 `SIG_BLOCK` `SIGPIPE`，再关闭读端写。旧模型会留下
  blocked pending，新模型应立即为 0；随后解除屏蔽再确认仍为 0。当时输出是
  `pipetest: ignore` 和 `pipetest: default`；F003.17 后第一行改为
  `pipetest: ignore EPIPE`。
- `test_process.c` 增加“已有 pending 改成 `SIG_IGN` 清位”“ignored 再发送不
  置位”“改回 `SIG_DFL` 后恢复 pending”三段 host 覆盖。

F003.11 边界：忽略只按每进程 handler 判断，没有新的进程状态；没有信号队列、
实时信号、`SIGSTOP/SIGCONT`，也没有改变默认终止路径。

## EINTR 与 SA_RESTART（F003.12）

F003.12 之前阻塞调用主要靠 `thread_sleep(1)` 轮询，信号只在返回 U-mode 前投递，
所以没有可打断点，也没有 `SA_RESTART` 的挂载位置。本任务先建立 EINTR，再让
`sigreturn` 决定是否重启原系统调用。

- 每个信号有 `sig_flags[32]`，只支持 `FORTUNA_SA_RESTART=1`。旧
  `SYS_SIGACTION(37)` 等价 flags=0；新增 `SYS_SIGACTION_FLAGS(43)`。设成
  `SIG_DFL/SIG_IGN` 时 flags 清 0。
- `process_signal_interrupt_pending()` 只返回“现在会打断阻塞调用”的信号：
  `SIGKILL` 优先且不受 `in_handler` 影响；其他信号在 handler 内延迟，屏蔽、
  `SIG_IGN` 和默认忽略的 `SIGCHLD` 不算。
- `SYS_FD_READ/WRITE` 先做一次非阻塞访问，只有得到 `PIPE_WOULD_BLOCK` 才进入
  “已阻塞”状态；之后每轮先检查信号再试 pipe，命中返回 `-3`。这样已有数据、
  普通文件和未阻塞的写不会被 pending 信号误伤，而已经阻塞的 pipe 仍可被打断。
  `SYS_WAIT` 先回收 ZOMBIE，再在 sleep 前检查；`SYS_SLEEP` 进入前和醒来后都
  检查；`tty_read_line` 先看已有输入队列，队列为空才检查信号。
- `trap_handler` 在 `ecall` 前把原始 `a0` 写入 `frame->pad[0]`（`pad[1]` 仍存
  内核栈顶），`sepc += 4` 后若系统调用返回 `-3`，记录 `restart_pc = sepc-4`
  和 `restart_a0`。
- `deliver_handler` 把 `restart_pc/restart_a0` 与该信号 flags 写进用户信号帧，
  帧从 136 B 增到 148 B。`sys_sigreturn` 恢复寄存器后，若当前 handler 的信号
  带 `SA_RESTART`，把 `sepc` 指回 `ecall` 并恢复原始 `a0` 重新执行；否则保留
  `-3`。handler 无论哪条路径都只运行一次。

F003.12 边界：只覆盖上述五个阻塞点；`SIGSUSPEND`/`SIGWAIT` 仍是轮询式等待，
被信号打断时沿用原有返回约定。`SA_RESTART` 重执行原始 `ecall`，不恢复用户
局部变量，也不模拟 `ERESTARTSYS` 内部返回；F003.12 当时没有备用信号栈、
信号队列或 `SIGSTOP/SIGCONT`，备用信号栈由 F003.13 补上，`SIGSTOP/SIGCONT`
由 F003.14 补上。

## 备用信号栈与 SA_ONSTACK（F003.13）

F003.12 让 handler 可以在信号帧里恢复原上下文，但信号帧始终放在原用户栈上。
F003.13 在不新增用户页的前提下，把唯一可写栈页切成两半：低半区作为备用栈，
正常栈仍从页顶向下生长。

- `struct process` 增加 `sig_alt_base/size/valid/active`，复用原
  `reserved[2]` 的位置，不扩大进程描述符尾部。
- 每个信号 flags 增加 `FORTUNA_SA_ONSTACK=2`；`SYS_SIGACTION_FLAGS(43)` 现在
  接受 `SA_RESTART|SA_ONSTACK`，设成 `SIG_DFL/SIG_IGN` 时 flags 清 0。
- 新增 `SYS_SIGALTSTACK(44)`，参数 `a0=base`、`a1=size`、`a2=oldp`。
  `base=size=0` 关闭；非空区间要求 16 B 对齐、`size >= 256`、完全落在
  `0x81006000..0x81007000` 内。`oldp` 非空时必须是用户栈上两个 `u32` 的
  可写范围，成功写回旧区间。handler 运行期间 `active=1`，修改返回 -1。
- `deliver_handler` 先取该信号 flags；若带 `SA_ONSTACK` 且备用栈有效，就把
  `sp = base + size`，148 B 信号帧放在备用栈顶，handler 的栈从帧下方开始；
  否则继续使用 `frame->regs[1]` 的普通用户栈。入口仍走 `process_signal_enter_alt`，
  记录本次是否在备用栈上。
- `sys_sigreturn` 的帧范围校验不变，因为备用栈也在
  `0x81006000..0x81006fff` 这一页内；恢复 `regs[1]` 后自然回到原栈，
  `process_signal_leave` 同时清 `sig_alt_active`。
- `fork` 复制 base/size/valid，但子进程 `active=0`；`exec` 经
  `process_signal_reset` 清空备用栈。

F003.13 边界：备用栈没有独立页，不能超出当前唯一可写用户栈页；不支持
`SS_AUTODISARM`、`sigaltstack` 查询返回 `SS_ONSTACK/SS_DISABLE` 状态字、
嵌套 handler 或 `SIGSTOP/SIGCONT`（后两者由 F003.14 补）。`/altstacktest`
用信号帧地址判断实际栈，覆盖 `SA_ONSTACK` 与禁用后的普通栈回退。

## SIGSTOP/SIGCONT 与 STOPPED（F003.14）

F003.13 之后 F003 只剩作业控制相关项，其中 `SIGSTOP/SIGCONT` 最自包含：
它复用现有信号、线程状态和 `sched_request()`，不引入新页表、新 syscall 或新
进程组字段。设计目标是“单线程冻结/恢复”，不是完整作业控制。

- 进程状态在 `PROCESS_ZOMBIE(5)` 后追加 `PROCESS_STOPPED=6`，线程状态在
  `THREAD_ZOMBIE(4)` 后追加 `THREAD_STOPPED=5`，既有数值不变。状态约束允许
  READY/RUNNING/BLOCKED -> STOPPED、STOPPED -> READY/ZOMBIE，不允许
  STOPPED -> RUNNING；恢复必须先 READY 再竞争。
- `sched_stop_process(p)` 只处理已绑定线程：READY/RUNNING/BLOCKED 时置
  `THREAD_STOPPED`，`set_thread_state` 同步进程状态，`sched_request()` 让当前
  CPU 换出；已是 STOPPED 返回 0，无绑定/ZOMBIE/无效返回 -1，新冻结返回 1。
- `sched_continue_process(p)` 只把 `THREAD_STOPPED` 放回 READY 并请求调度；
  未停止返回 0。它不恢复被冻结前的 BLOCKED 原因，阻塞 syscall 的内核栈循环
  会在重新获得 CPU 后自行重判。
- `SYS_KILL` 去掉对 19 的拒绝：SIGSTOP 清掉 pending 的 SIGSTOP 位后冻结，
  避免 SIGCONT 后再次停住；SIGCONT 先解冻再投递给 handler，DFL/IGN 忽略；
  SIGKILL 先解冻再投递，否则 STOPPED 进程永远收不到致命信号。
- `deliver_signals` 兜底处理“pending 中出现 SIGSTOP”：清位并冻结后直接返回。
- `process_signal_interrupt_pending` 把默认 SIGCONT 当作默认忽略，不打断
  阻塞系统调用；有 handler 时仍可打断并投递。`sigaction` 仍拒绝
  `SIGKILL/SIGSTOP`，允许 SIGCONT。
- `/stopconttest`：父进程等子进程装好 SIGCONT handler 并同步后 `SIGSTOP`，
  睡 3 tick 用 `user_proc_state` 确认 PSTATE=6；`SIGCONT` 后确认脱离 6 且
  handler 打印；再次 `SIGSTOP` 后直接 `SIGKILL`，`wait` 得到
  `0x80000009`。

F003.14 边界：只冻结绑定线程和进程状态，不冻结同组其他进程；没有作业控制、
控制终端和 `SIGTSTP/SIGTTIN/SIGTTOU`；STOPPED 只对 `kill` 可见，`wait` 不会
因 STOPPED 提前返回；恢复不保留原阻塞原因。

## 进程组与会话（F003.15）

F003.14 之后剩下的作业控制能力可以拆成两层：先有 PGID/SID，再做终端前台组。
F003.15 只做第一层，目标是让组信号和会话隔离可用，仍不做完整作业控制。

- `struct process` 增加 `pgid/sid`，`process_alloc()` 置为自身 PID，
  `process_clear()` 清零；`SYS_FORK` 成功创建子进程后显式把 `pgid/sid`
  覆盖为父进程值，`exec` 不清除，所以 `exec` 后身份不变。
- 组和会话都没有独立对象，`process_group_exists()`/`process_session_exists()`
  扫描 16 个进程槽判断是否有活成员；PID 回收后组可重新出现，不维护引用计数。
- `SYS_SETPGID(46)`：`a0=0` 取自己，`a1=0` 取目标 PID。拒绝会话组长
  （`pid==sid`）、`pgid` 与目标不同会话、`pgid` 不存在且不等于目标 PID。
  允许自己或直接子进程调用，比 POSIX 少了“子进程已 exec”检查。
- `SYS_SETSID(48)`：拒绝已是组长的进程，成功置 `sid=pgid=pid`；新会话没有
  控制终端。`SYS_GETPGID(45)`/`SYS_GETSID(47)` 的 `a0=0` 取自己，非零只允许
  自己或直接子进程，比 POSIX 的“任意同会话进程”更严格。
- `SYS_KILL` 先按符号解析：`pid>0` 单进程并保持“自己/直接子进程”权限；
  `pid==0` 取当前组；`pid<0` 取组 `-pid`。组路径用
  `process_signal_can_send_group()`，只要同会话就允许，逐槽匹配 `pgid`、
  跳过 UNUSED/ZOMBIE，至少投递一个才返回 0。没有 `pid==-1` 全部进程扩展。
- 抽出 `kill_deliver(p, sig)`：保留单目标的 SIGSTOP 冻结、SIGCONT 解冻后投递、
  SIGKILL 先解冻再投递、`sig=0` 探活和 BLOCKED 唤醒；组循环只负责选目标。
- `/pgrptest`：A `setpgid(0,0)` 自建组，C `setsid()` 开新会话，B
  `setpgid(0,A_pid)` 加入 A 组；父进程用 pipe 同步后校验三个身份和
  “会话组长不能改组”。`kill(-A,SIGSTOP)` 后 A/B 为 PSTATE 6、C 不受影响；
  `SIGCONT` 恢复 A/B；`kill(-C,SIGKILL)` 跨会话必须 -1；`kill(-A,SIGKILL)`
  后 `wait` A/B 都是 `0x80000009`，最后单独杀 C。

F003.15 边界：当时没有控制终端、终端前台进程组、`SIGTTIN/SIGTTOU/SIGTSTP`、
孤儿组规则和 `wait` 的 STOPPED/CONTINUED 状态；F003.21 后来补了控制终端
会话和前台组查询/设置，这三个信号和 I/O 拦截由 F003.25 补上。`setpgid` 不检查 exec，
`getsid/getpgid` 不能查询任意同会话进程；组信号是逐个 `process_signal_send`，
不是原子组操作。

## shell 输入重定向（F003.16）

F003.16 只补 shell 的 `<`，不改系统调用：fd 表、`SYS_OPEN`、`SYS_DUP` 和
`SYS_DUP2` 已足够。

- 行解析把 `|`、`>`、`<` 都当操作符，遇到第一个即截断；左右为空时统一报
  `sh: incomplete redirection`。
- `run_redirect(text, path, output)` 用 `output` 同时选择目标 fd 1/0 和打开
  权限 `FD_WRONLY/FD_RDONLY`，因为这两个常量正好是 1/0。
- 输入路径：`SYS_DUP(0)` 保存 stdin，`SYS_OPEN(path, RDONLY)` 打开已有可读
  文件，失败打印 `redirect: not readable: <path>` 并返回；成功则
  `SYS_DUP2(file,0)`、关闭原 fd、执行左侧命令，再 `SYS_DUP2(saved,0)` 恢复。
- 成功提示保留输出路径的 `redirect: fd1 -> <path>`，输入路径打印
  `redirect: fd0 <- <path>`；恢复 fd0 后下一条 shell 命令仍从终端读。
- `sink` 从 fd0 读到 EOF，因此 `sink < /README` 是最直接的验收；`cat` 自己
  `open` 路径，不用 fd0，不能用来验证 `<`。`/missing` 走打开失败路径。
- 只接受已有可读文件，没有 truncate、`>>`、引号/转义和重定向组合。

F003.16 边界：当时 shell `.user` 已到 16,304 B，16 KiB 代码页只余 80 B；再加
命令或解析逻辑前必须先减体积。多段管道仍未做，右侧仍固定 `sink`。

## 无读端 EPIPE（F003.17）

F003.17 只改公开返回码：无读端 pipe 写仍投递 `SIGPIPE(13)`，但写调用在
用户能继续执行时返回 `EPIPE(-32)`，不再用笼统的 -1。这样 `SIG_IGN` 或
屏蔽 SIGPIPE 的程序能区分“无读端”和其他失败。

- `pipe.h` 的 `PIPE_NO_READER` 从 -3 改为 -32；`pipe_write` 无读端时返回该值，
  `fd_write` 原样透传。
- `syscall.h` 增加 `FORTUNA_EPIPE(-32)`；`user/lib.h` 增加 `EPIPE(-32)`。
  `sys_fd_write` 检测到 `PIPE_NO_READER` 后投递 SIGPIPE，并把
  `FORTUNA_EPIPE(-32)` 写入 `a0`，所以忽略/屏蔽路径得到 -32。
- 默认 SIGPIPE 行为不变：信号在返回 U-mode 前终止进程，用户看不到返回码。
- `pipetest.c` 的忽略段和默认段都改用 `EPIPE` 断言；忽略段输出改为
  `pipetest: ignore EPIPE`，默认段仍验证退出码 `0x8000000d`。
- `test_fd.c` 的满 pipe/无读端用例直接断言 `fd_write` 返回 -32，host 侧
  固定公开值。

F003.17 边界：只覆盖匿名 pipe；零长度写仍先返回 0，不生成 SIGPIPE；没有
`EPIPE` 的 errno 全局变量或 `errno.h`，错误码直接由 syscall 返回；默认
SIGPIPE 终止路径不返回 -32。

## 追加重定向（F003.18）

F003.18 只补 shell `cmd >> path`，仍复用 `SYS_OPEN/SYS_DUP/SYS_DUP2` 和
VFS，不新增 syscall。

- `fd.h` 增加 `FD_APPEND(4u)`，`fd_entry` 增加 `append`。`fd_open` 先校验
  `mode = flags & 3`，拒绝 `mode > FD_RDWR`、未知位和
  `FD_APPEND|FD_RDONLY`；append fd 的 offset 设为 `node->size`。
- `fd_write` 对 append fd 调 `vfs_append_node`，否则仍调 `vfs_write_node`。
- `vfs_append_node` 以 node size 为 offset 调底层写回调，成功后自己递增
  `node->size`；`sys_vfs_append` 不再重复 `vfs_set_size`，避免尺寸加两次。
- `fd_dup/dup2/fork` 的 `entry_copy` 必须复制 `append`。shell 重定向会
  `user_dup2(fd, 1)` 后关闭临时 fd；如果不复制，fd1 变成普通写，offset 已在
  EOF 时写失败，表现为“提示成功但文件不变”。
- shell parser 把 `>>` 识别为模式 2，`run_redirect` 用
  `FD_WRONLY|FD_APPEND` 打开，成功后打印 `redirect: fd1 >>`。
- host `test_fd` 新增独立 `/ap` 节点、增长写回调、`vfs_append_node` stub，
  覆盖 offset=EOF、连续追加、`FD_RDWR|FD_APPEND` 读到 0、非法组合和
  `dup2` 后仍 append。

F003.18 边界：只支持已有普通文件，没有 `O_CREAT/O_TRUNC`；ramfs 只读节点
在 `fd_open` 阶段失败。`>>` 只支持单文件单命令，不支持多段管道、引号、转义
或重定向组合。F003.18 当时 shell `.user` 为 16,336 B，五页 20 KiB 余 4,144 B。

已知限制：同一镜像连续执行两次 `cat /disk/hello.txt` 会在第二次输出末尾触发
`sched_on_trap` 缺页 panic；F003.18 修复前已能复现，和 append 写入路径没有
直接关系，未纳入本次提交。

## 文件删除（F003.19）

F003.19 增加 `SYS_VFS_REMOVE(49)`，只作用于 FortunaFS 的普通文件，不改变
ramfs 只读节点。

- `sys_vfs_remove(a0=path)` 用 `copy_user_string` 把路径拷进
  `path[VFS_NAME_MAX+1]`，调用 `fortunafs_remove()`；失败写 `a0=-1`，成功写 0。
- `remove_file()` 要求磁盘已挂载、路径能 `parse_disk_name`、能 `vfs_lookup`
  且节点有写回调。ramfs 节点、目录 `/disk`、不存在路径都在这里失败。
- 读 root inode 后校验 `mode=DIR`、`blocks=1`、`size<=512` 且 `size%32==0`，
  遍历 32 B 目录项找名字；目标 inode 必须是 `FILE` 且 `blocks<=4`。
- 删除顺序：把目标项之后的 32 B 项逐项前移，末项清零，`root.size -= 32`；
  写回目录块并 `save_inode(root_inode)`；再清零目标 inode 的
  `mode/size/blocks/direct` 并 `save_inode(ino)`；最后 `vfs_unregister(vpath)`。
- `vfs_unregister()` 清空节点的 `used/name/data/size/inode/read/write/truncate`，
  槽可被下一次 create 复用；找不到返回 -1。
- FFS1 没有块位图，数据块释放依赖 `block_in_use()` 扫描 inode 表；inode 清零
  后，其直接块自然回到可分配集合。根目录 inode 不回收。
- VFS 静态节点从 13 扩到 20；F003.19 时 ramfs 13 个文件加干净磁盘 4 个文件占
  17 槽，留 3 个空槽供 create。`VFS_MAX_NODES` 增大会线性增加 bss。
- host `test_vfs` 覆盖注册、查找、注销、重复注销、槽复用、满容量拒绝和
  全量注销；`/unlinktest` 覆盖两个文件删第一个（中间目录项压缩）、删一留一、
  删除后 reopen 失败、同名重建、目录/只读/不存在路径拒绝。

F003.19 边界：不删除目录、不递归、不检查打开 fd、不回收根目录 inode；删除
后旧 fd 仍保存节点槽，但节点已清空，读写返回 -1。删除同样不是事务：目录块
写成功而 inode 清零失败时，会留下无目录项但仍占用的 inode。

## 文件重命名（F003.20）

F003.20 增加 `SYS_VFS_RENAME(50)`，只在已挂载 FortunaFS 的同一层目录内改
普通文件名，不移动数据，也不改变 inode。

- `sys_vfs_rename(a0=old, a1=new)` 依次用 `copy_user_string` 拷贝两个路径到
  `VFS_NAME_MAX+1` 缓冲；任一失败写 `a0=-1`，成功写 0。
- `rename_file()` 要求 `fs_mounted`、两个路径都能 `parse_disk_name`、旧节点
  存在且 `write != 0`、新节点不存在。旧名和新名相同且旧节点存在时直接返回 0，
  不读写磁盘。
- 根目录校验与删除一致：`mode=DIR`、`blocks=1`、`direct[0]` 在数据区、
  `size<=512` 且 `size%32==0`。遍历目录项定位旧项，确认新名字没有被其他项
  占用，并重新读取目标 inode 确认是 `FILE` 且 `blocks<=4`。
- 修改顺序是：先 `vfs_rename(old, new)` 在原地改 VFS 节点名；再清零目录项的
  24 字节名字段、写入新长度和新名字；最后 `block_write` 写回目录块。写块
  失败时调用 `vfs_rename(new, old)` 回滚 VFS 名称，返回 -2。
- `vfs_rename()` 先去前导 `/`，校验新名长度，找旧节点并确认新名字未被其他
  used 节点占用；通过后直接改 `nodes[old_index].name`，不新增/释放槽，也不动
  `data/size/inode/read/write/truncate`。同名返回 0。
- 成功路径不移动 32 B 目录项、不改 `root.size`、不写 root inode、不写 inode
  表，因此数据块和文件内容完全不变；打开中的 fd 指向同一个 VFS 节点，改名后
  继续读写的仍是原文件。
- `/renametest`：改名前写 4 B 并追加 2 B；改名后旧名 open 失败、新名读到
  `AAAABB`；目标已存在时拒绝且源文件保持可读；同名调用返回 0；删除目标后
  再改名成功；最后把 4 B `KEEP` 文件改成 `rename_final.txt` 并留在盘上，
  重启后 `ls` 为 5 个文件、`cat` 内容仍是 `KEEP`。
- host `test_vfs` 增加 `vfs_rename` 的正向改名、旧名消失、指针不变、改名回旧
  名、同名 no-op、缺失源和目标冲突。ramfs 增加 `/renametest`，F003.20 时为
  14 个文件；加干净磁盘 4 个文件共 18 个 VFS 槽。

F003.20 边界：只在同一个 `/disk` 根目录内改名，不支持跨目录 `move`、目录
重命名或覆盖已存在目标；名字仍受 24 字节上限。没有打开 fd 表检查，改名后
旧 fd 继续有效并指向原文件。改名不是事务：目录块写失败会回滚 VFS 名称，
但若设备已在底层写入后返回错误，重启后可能看到新名；没有 fsck 或日志恢复。
VFS 节点名和磁盘目录项仍是两套状态，单核调用期间无并发。

## 控制终端与前台进程组（F003.21）

F003.20 之后终端仍只有输入队列，进程的 `pgid/sid` 和终端没有关联。F003.21
补最小控制终端状态：一个 console 控制会话、一个前台进程组，以及查询/设置
两个 syscall；不实现 `SIGTTIN/SIGTTOU/SIGTSTP` 和 I/O 拦截。

- `tty.c` 增加 `console_session/console_fg_pgrp`，`tty_init()` 清零。
  `tty_claim_controlling(sid, pgid)` 只允许第一次调用，参数非 0 才成功；
  `main.c` 在 `process_alloc()` 得到 PID 1 后立即用 `shell->sid/shell->pgid`
  认领。认领发生在建立 shell 用户线程之前，因此后续 fork/exec 都继承该会话。
- `tty_foreground_pgrp(sid)` 只在 `sid` 等于 `console_session` 时返回前台组，
  其他会话返回 0；`tty_set_foreground(sid, pgid)` 只允许 console 会话平移
  前台组，参数非法返回 -1。状态是纯内存全局值，不写盘、不随进程退出释放。
- `process_group_in_session(pgid, sid)` 扫描非 UNUSED/ZOMBIE 进程，要求同时
  匹配组和会话；用于拒绝已死组、跨会话组和不存在的组。组仍没有独立对象。
- `SYS_TCGETPGRP(51)`：`a0` 必须在当前进程 fd 表里是 `FD_TYPE_TTY`，然后
  返回调用者 `sid` 的前台组；fd 越界、pipe fd、fd 已关闭或非控制会话返回 -1。
- `SYS_TCSETPGRP(52)`：在 `tcgetpgrp` 的检查之外，要求 `a1` 非 0、
  `process_group_in_session(a1, 调用者 sid)` 为真，再调
  `tty_set_foreground()`。成功只改 `console_fg_pgrp`，不停止、不唤醒进程。
- `setsid` 把 `sid/pgid` 都改成自身 PID，之后 `sid != console_session`，
  `tcgetpgrp/tcsetpgrp` 都返回 -1；父进程也不能把 console 前台组设到该子会话
  的组。没有 `TIOCSCTTY`，console 不能被第二个会话重新认领。
- `/jobctltest`：先自查询 fd0/fd2 并设置自身组；检查 fd9、pipe fd、关闭后的
  原 fd0、`pgid=0` 和 9999 失败。子进程 A 自建组，父进程 `tcsetpgrp` 切到 A
  组，A 通过 pipe 被放行后看到自己的组，父进程再切回。子进程 B `setsid()`
  后查询和设置都失败，父进程跨会话设置也失败。带盘/无盘输出相同。
- host `test_process` 增加 `process_group_in_session()` 的同会话、跨会话和
  不存在组断言；`test_vfs` 的容量循环跟随 `VFS_MAX_NODES=22`。

F003.21 边界：`tcsetpgrp` 不检查调用组是否在后台，不产生 `SIGTTOU`；TTY
`read/write` 不按前后台拦截，也不产生 `SIGTTIN`；没有 `SIGTSTP`、作业表、
`wait` 的 STOPPED/CONTINUED 状态和孤儿组规则。console 会话固定为 PID 1，
shell 退出/重启后不会重新认领。前台组只影响查询值，不改变调度或信号投递。

## TTY 前后台读写与停止信号（F003.25）

F003.21 只有前台组状态，后台进程仍可直接读写 console。F003.25 把前台组
状态接进 TTY I/O 路径，并补齐三个作业控制信号的默认停止动作。

- 新增 `FORTUNA_SIGTSTP(20)`、`FORTUNA_SIGTTIN(21)`、`FORTUNA_SIGTTOU(22)`；
  `FORTUNA_SIG_MAX` 仍是 31，pending/屏蔽位图不扩容。
- `tty_process_is_foreground(p)`：`p==0` 或没有 console 控制会话时放行；
  `p->sid != console_session` 时放行，表示进程没有该控制终端；同会话时
  只有 `p->pgid == console_fg_pgrp` 才算前台。
- `tty_check_read()` 对后台组投 `SIGTTIN`，`tty_check_write()` 投
  `SIGTTOU`；如果目标已把该信号设为 `SIG_IGN`，检查直接放行，不制造
  无效 pending。`sys_read/sys_write/sys_fd_read/sys_fd_write` 在拦截时返回
  `-3`，返回 U-mode 前的 `deliver_signals()` 把进程停住。
- 只拦截 TTY：`SYS_READ` 和 `SYS_WRITE` 是 console 语义；`SYS_FD_READ/WRITE`
  先用 `FD_TYPE_TTY` 判断，pipe 和普通文件不受影响。
- `deliver_signals` 在 `SIG_IGN` 分支之后增加默认停止分支：SIGTSTP/SIGTTIN/
  SIGTTOU 的 `SIG_DFL` 调 `sched_stop_process()` 后返回，不进入
  `terminate_process()`；用户 handler 仍按普通用户栈投递。
- trap 入口在 `ecall` 前检查待决 `SIGKILL`。从 STOPPED 恢复的进程如果先
  进入 `SYS_EXIT`，原来的“系统调用后再投递”顺序会让退出码赢过 SIGKILL；
  现在先投递并 `sched_on_trap()`，再执行系统调用。
- `/ttictest`：TTIN 子进程后台读 fd0，父进程确认 PSTATE=6 后 SIGKILL；
  TTOU 子进程后台写 fd1，父进程切前台组并 SIGCONT，子进程重试成功后用
  pipe 回报；TSTP 子进程由父进程 `kill(20)` 停住，SIGCONT 后 SIGTERM。

F003.25 边界：`tcsetpgrp` 仍不检查调用者是否在后台、也不投 `SIGTTOU`；
停止/继续靠显式 `kill`。TTY I/O 仍按 1 tick 轮询，不是等待队列；
`SIGTTIN/SIGTTOU` 被屏蔽时不会强制停止。没有 COW、按需分页和用户堆增长。
F003.27 补上作业表和后台 `tcsetpgrp` 检查，边界见下一节。

## shell 作业表与 wait 事件（F003.27）

F003.25 能让后台进程停下，但 shell 既看不到停止，也没有作业身份。

- `SYS_WAIT` 的 `a2` 新增 `WUNTRACED=1`、`WCONTINUED=2`，其他位返回 -1。
  默认 0 仍只等退出。STOPPED 事件写成 `0x40000000|sig`，恢复事件写成
  `0x20000000`；退出码和 `0x80000000|sig` 的旧编码不变。
- 进程增加 `stop_sig` 和 `continued`。`sched_stop_process()` 记录最近一次
  停止信号；`sched_continue_process()` 清掉未报告的 `stop_sig` 并置
  `continued`。wait 取走 STOPPED 后清 `stop_sig`，避免同一状态重复上报；
  选择子进程时先取 continued，再取 stopped。
- `kill_deliver()` 对 SIGSTOP 和默认动作的 SIGTSTP/SIGTTIN/SIGTTOU 在发送点
  调 `sched_stop_process()`，并清掉刚置的 pending。这样从 STOPPED 恢复后
  再次收到 TSTP 时，不会出现“sleep 连续返回 -3，但信号没赶上投递”导致
  作业直接跑完退出；自定义 handler 和 `SIG_IGN` 仍走原路径。
- `sys_tcsetpgrp()` 先查控制会话和前台组；调用组不在前台时，如果 SIGTTOU
  既未 `SIG_IGN` 也未屏蔽，就投 `SIGTTOU` 并返回 -3，默认动作在返回
  U-mode 前把调用者停住。忽略或屏蔽时允许切换，shell 收回终端靠这一条。
- shell 在 `user_main` 栈上放 `struct shell_job jobs[4]`，启动时把 SIGTTOU/
  SIGTTIN/SIGTSTP 设为 `SIG_IGN` 并 `tcsetpgrp` 到自己组。`spawn` 的 child
  恢复三个信号默认动作、`setpgid(0,0)`，父进程再 `setpgid(pid,pid)` 并
  登记 pid/pgid；第 5 个作业报 `job table full`。
- `jobs` 逐槽用 `SYS_PROC_STATE` 查 PSTATE，ZOMBIE 就地 `wait` 回收并释放
  槽；`fg <job>` 切前台、对 STOPPED 作业发 SIGCONT，再
  `wait(WUNTRACED)`，停止或退出后切回 shell 组；`bg <job>` 只对 STOPPED
  作业发 SIGCONT。
- `/jobctltest` 增加后台 tcsetpgrp 两条：SIGTTOU 默认时子进程被停住；
  SIGTTOU 被屏蔽时直接切前台组、子进程正常退出。`/stopconttest` 增加
  WUNTRACED/WCONTINUED 两段；`/ttictest` 的子进程显式恢复默认动作。
- shell 实跑 `spawn → jobs → kill 2 19 → jobs → bg 1 → jobs` 得到
  running → stopped → resumed → none；`fg 1` 恢复停止作业并等待退出；
  4 个作业后第 5 个 `spawn` 报满。

F003.27 边界：作业表固定 4 槽，只存 pid/pgid/状态，不存命令行；`jobs` 靠
轮询而不是 SIGCHLD 等待队列。wait 只有 stop/continue 单标志，不是事件队列，
未报告的停止事件会被后续 SIGCONT 清掉。没有终端行规程，Ctrl-Z 不会自动向前台
组发 SIGTSTP；没有孤儿组规则、stopped 作业超时清理或 `tcsetpgrp` 自动回收。

## 虚拟内存与分片机（F003.28）

两个术语，指两件不同的事，不要混用：

- **虚拟内存**：内核许给分片机的一片广阔地址空间。只记账，不占物理页；
  什么时候真正占页，由分片机第一次读写决定。
- **分片机**：一片隔离出来的实际内存空间。一台分片机有自己的一份 Sv32 页表、
  一片由虚拟内存许诺出来的地址空间，物理页则向分片机存储按片领取。

合起来是一句话：虚拟内存许下空间，分片机把空间落到片。

实现上两个机制分开：

- 虚拟内存用 `struct vm_area` 数组（每台分片机 4 段）只存 base/size/prot。
  新建分片机时默认许下 `0x81008000`–`0x82000000` 的 16 MiB，页表一个页都不建。
- 分片机存储是 `frame_pool[1024][4096]` 加一张 32 字位图，合计 4 MiB，全局共享，
  不按分片机配额。`vm_fault(va, write)` 查虚拟内存表，命中就取一片、填二级
  页表、返回 0；`trap.c` 此时不改 `sepc`，直接重执那条指令，所以 U-mode 看不到
  这次缺页。未命中、权限不符或存储空了，一律返回 -1，仍按 SIGSEGV 投递。

16 MiB 虚拟内存对 4 MiB 存储是 4 倍 overcommit；存储空了就是 OOM，
没有 swap、没有回收、没有“先假装成功”。

页表结构：每台分片机 1 张 Sv32 根表加 4 张二级表，对应 4 个 4 MiB 窗口。
窗口 0 的低端仍是代码（6 页）、guard（1 页）、栈（1 页），堆从窗口 0 的
`0x81008000` 起接下去，跨窗口访问由窗口号直接索引。

`fork` 出来的分片机不共享父页：`vm_space_clone` 遍历父机二级表里落在存储中的
有效片，逐片取新片并复制内容，页表项权限位照抄；存储不够时释放已经拿到的片
并返回 -1，`fork` 失败而不是半成品。子机改自己的片不影响父机，`/vmtest`
用这个验证隔离。

内核页表从 1 个 4 MiB 大页扩到 4 个（16 MiB）。分片机存储与每台分片机的
静态页都是编译期数组，只映第一个大页时，访问存储尾部会掉进没有处理器的
S-mode 缺页，表现为 `shell ready` 之后完全静默——这是接入时踩到的真实故障，
不是假设。

### 内核态进程也吃自己的分片机

分片机不是只给 U-mode 用的。`trap.c` 原先见到 `sstatus.SPP = 1` 的缺页一律
panic；行为核进程搬进来之后，这条改成：地址落在当前进程的许诺区里就兑一片、
重执，落空才算内核故障。取指错误不兑现——那只能是页表本身坏了。

许诺的语义因此对齐：**谁碰自己分片机里许下的地址，都由同一套逻辑兑现**，
跟访问者跑在哪个特权级无关。内核态进程不需要 U 模式的隔离，但它需要一片
属于自己的地址空间。

### 行为核是后台进程，不是内核里的一块静态内存

`memoria` 的权重体 462124 字节（462 KiB，113 片）。早先它是内核 BSS 里的一个
静态数组，编译时给 `MEM_W_DYNAMIC` 之后只剩一个指针，由 `mem_attach` 指到
自己的堆首 `0x81008000`，第一次 `mem_init` 的 memset 就地触发 113 次缺页，
按片领完就位。

于是 `memoria` 是一个普通进程：`ps` 里 pid 2、priority 8、fair 列，有自己的一台
分片机（`shard=1`），跟 shell 同列竞争。它跑 S 模式，因为只要地址空间，不要
隔离；它要能被看见、被记账，不要被当成内核的一部分藏起来。

存储相应从 512 片扩到 1024 片：113 片常驻行为核，400 片给 `/vmtest` 的连吃
测试，剩下的给 shell 和 fork。

`/vmtest` 的连吃上限从 600 页改到 1400 页：存储变大之后，600 页吃不穿池子，
原来那条“碰空必须是 SIGSEGV”的断言就失效了。

`/faulttest` 的默认动作测点从 `0x81008000` 挪到 `0x83000000`：前者现在是
虚拟内存区，会被兑现，不再是“未映射地址”。guard 页测点不变。

`/vmtest` 五项：低端 `0x81100000` 写读、跨窗口 `0x81400000`、末页
`0x81fff000`、fork 后同 VA 内容独立、连续兑现 400 页后存储空了仍 SIGSEGV。

边界：没有 swap、没有 COW、没有 `mmap`/`munmap`（虚拟内存只在创建分片机时由
内核许下）、每台分片机最多 4 段。存储是全局位图，不按分片机限额，也不回收单个页；
进程退出时整台分片机的片一次性还回位图。存储耗尽时分片机直接收到 SIGSEGV，
而不是阻塞或扩容。

## 行为本能：避障（F003.29）

行为层原先只有一条"顶住就刹"的规则：`SKILL_AVOID` 把油门清零，方向仍由目标
给。车于是停在石头前面顶着，车头照旧指着目标——那是刹车，不是避障。

现在 `common/skill` 的避障分三段扇区取最近表面距离：正前 ±15°、左侧
15°–75°、右侧 15°–75°，`surf = 距离 - 半径`。扇区之外（正侧方、背后）这
一拍不参与。四件事决定一拍怎么走：

- **危险度**：3.0 m 到 1.0 m 线性映射到 0..1。转向量 = 侧别 × 0.70 × 危险度
  × 习惯增益 × 方位余弦。乘方位余弦是因为障碍被甩到侧前方后还在满舵拐，车
  会绕着它画圈——量到过一次 head-on 跑出 `(5.24, 2.59)`，横向偏五米、只前进
  两米半。
- **缝隙优先**：正前距离不短于两侧时判为"缝在正前"，不侧移，直着穿，只按
  两侧距离差做微调。穿缝状态一旦成立就持续，退到 3.0 m 以外才解除；否则一侧
  石头先转出扇区会被读成"另一边更空"，穿到一半打方向就是抖动。
- **侧别锁定**：选定往哪边让就不再改，只有贴进 0.55 m 内连续 20 拍才满舵
  后退脱困。
- **油门**：`0.55 + 0.45 × (1 - 危险度)`，正前 0.55 m 以内转后退。下限不压到
  0.3：低速把转弯半径压小，贴着石头转，反而更早蹭上。

习惯化负责去习惯：连续危情时增益每拍减 0.05，最低 0.35；脱离 10 拍后每拍加
0.10 回到 1.0。同一块石头反复出现，转向越来越敷衍，安静一会儿才恢复。

边界：只做近距反应，不预测运动障碍，不做全局路径规划；三段扇区之外不看；
卡住判据用距离不用速度，因为没有速度反馈。

## virtio-blk（P4.1）

`drivers/virtio_blk.c` 是 VFS 持久层的硬件底座，不直接解析文件。

- QEMU `virt` 有 8 个 virtio MMIO 槽，基址 `0x10001000 + i*0x1000`；
  扫描 magic `0x74726976`、version 1/2、device id 2。
- legacy 用 `GuestPageSize=0x028`、`QueueNum=0x038`、`QueueAlign=0x03c`、
  `QueuePFN=0x040`；used ring 对齐到 4 KiB，放在 `queue_mem + 4096`。
- modern 用 `QueueReady=0x044`、desc `0x080/0x084`、avail `0x090/0x094`、
  used `0x0a0/0x0a4`；协商高 32 位的 `VIRTIO_F_VERSION_1`。
- 两种路径都是 8 项 split queue、4 KiB 对齐；请求是 16 字节头 + 512 字节
  数据 + 1 字节状态，共 3 个描述符，`fence` 后写 `QueueNotify`。
- 读请求用 `VIRTIO_BLK_T_IN`，数据描述符带 `VIRTIO_DESC_F_WRITE`；写请求用
  `VIRTIO_BLK_T_OUT`，数据描述符不带写标志，设备从内存读。
- 完成靠轮询 used ring，超时 2,000,000 个 `rdtime` 单位；收到 used 后写
  `InterruptACK`，不依赖设备中断。
- `main.c` 在 `vm_enable()` 前初始化 virtio-blk 和块缓存，然后调用
  `fortunafs_mount("disk")`；无设备时静默跳过。`make disk` 生成 1 MiB
  FortunaFS 测试盘，`make run-disk` 挂载。

这是最小同步块路径：每次一个 512 B 读或写，没有散列描述符链、DMA 缓存维护、
批量请求和分区扫描。P4.3 的块缓存只在这一层上缓存扇区。

## 块缓存（P4.3）

`block_cache.c` 位于 virtio-blk 和 FortunaFS 之间，固定 8 个槽：

- 每个槽保存 sector 号、512 B 数据和 valid 位；按 sector 线性查找。
- `block_read()` 命中直接复制；缺失时调用 `virtio_blk_read()` 并填槽。
- `block_write()` 先写穿到设备，成功后再更新已有槽或填入空槽；失败时
  失效对应槽。没有 dirty 位、回写或预读。
- 替换用 round-robin，`block_cache_init()` 清空槽和命中/缺失/写穿计数。
- `SYS_BLOCK_STAT` 和 shell `cache` 读取三个计数；写穿保证重启后数据已在
  设备侧，不依赖缓存落盘。

## FortunaFS（P4.2 / P4.3 / P4.4）

`fortunafs.c` + `mkffs.c` 是第二层 VFS 的最小持久后端。磁盘格式固定为：

```text
sector 0         superblock
sector 1         inode table，16 个 32 字节 inode
sector 2         根目录数据块
sector 3..       文件数据块
```

- superblock：magic `FFS1`、version 1、block size 512、total blocks、
  inode start/count、root inode、data start。
- inode 32 字节：mode（目录/文件）、size、块数、4 个直接块指针。
  单文件最多 4×512 = 2 KiB，没有间接块。
- 目录项 32 字节：inode、名字长度、24 字节名字。
- 根目录只占一个块，最多 16 项；`mkffs` 生成的干净镜像有 `hello.txt`
  （991 B，2 块）、`long.txt`（1520 B，3 块）、`README`（480 B，1 块）、
  `scratch.txt`（128 B，1 块，供覆盖写测试）。P4.4 可在这 4 个文件之外创建
  空文件，但受 VFS 节点数和根目录容量限制。
- `mkffs.c` 是 host 端生成器，生成 1 MiB `build/rv32/disk.img`；不链接内核。

挂载流程：

1. `main.c` 在 `vm_enable()` 前初始化 virtio-blk 和块缓存，调用
   `fortunafs_mount("disk")`。
2. 读 sector 0 校验 superblock；读 root inode 和根目录块，保存全局
   `root_inode`。
3. 遍历目录项，校验 inode 的 mode、size、4 个直接块范围。
4. 用 `disk/<name>` 前缀注册 `vfs_register_file(name, size, inode, read,
   write, truncate)`；读写/截断回调分别是 `read_file/write_file/truncate_file`，
   `SYS_VFS_REMOVE` 另走 `fortunafs_remove()`，`SYS_VFS_RENAME` 另走
   `fortunafs_rename()`，不改回调签名。
5. 全部成功后置 `fs_mounted=1`；无设备或镜像无效时不注册，ramfs 仍然可用。

读取路径：

- `vfs_read_node(node, offset, buf, len)` 对 ramfs 直接复制 `.rodata`；
  对 FortunaFS 调用回调。
- 回调按 `offset/512` 找块、按 `direct[]` 读扇区、再拷需要的字节。
- `SYS_VFS_READ` 的参数是 `a0=槽/a1=offset/a2=缓冲/a3=容量`；
  用户 shell 的 `cat` 循环推进 offset，所以 991 B 和 1520 B 的文件都能读完。
- `SYS_EXEC` 也通过 `vfs_read_node()` 读文件，ramfs 的 `/exec` 行为不变。

覆盖写与追加（P4.3 / P4.4）：

- `SYS_VFS_WRITE` 参数是 `a0=槽/a1=offset/a2=缓冲/a3=长度`；
  `vfs_write_node()` 先检查 `offset <= size` 且 `len <= size-offset`，再查
  `node->write` 回调。ramfs 没有写回调，返回 -1。这个旧接口只覆盖已有字节，
  不扩展文件。
- `fortunafs.write_file()` 重新读 inode，按 `offset/512` 分块；只有
  `offset == inode.size` 才进入扩展路径。扩展时按新大小计算块数，缺块用
  `alloc_blocks()` 从 `data_start..total_blocks-1` 找未被任何 inode 直接块
  引用的最低块；新块先清零，最后一块写完后清零块尾，数据写入成功后再
  `save_inode()` 更新 size/blocks/direct。
- 覆盖写路径不改 inode；跨块时逐块 `block_read()` 读整块、改目标字节、
  `block_write()` 写穿。
- `SYS_VFS_APPEND` 参数是 `a0=槽/a1=缓冲/a2=长度`；`vfs_append_node()` 以
  `offset=node->size` 调用同一个写回调，成功后 `vfs_set_size()` 更新 VFS 节点。
  这条路径绕过 `vfs_write_node()` 的“不得超过已有 size”检查。
- shell `write <path> [@offset] <text>` 是单次覆盖写的入口；
  `write /disk/long.txt @500 ...` 可验证跨 512 B 块边界。`append <path> <text>`
  是追加入口，单次命令行文本受 128 字节输入行限制。

创建与截断（P4.4）：

- `SYS_VFS_CREATE` 参数是 `a0=路径`，返回 0/-1；只接受
  `disk/<name>` 或 `/disk/<name>`，拒绝嵌套 `/`、空名字、超长名字。
- `fortunafs_create()` 先检查 `fs_mounted`、路径、重名和 VFS 空槽；再检查
  根目录是否还能放一个 32 B 项。然后 `find_free_inode()` 从 inode 1 起跳过
  root，找 mode/size/blocks/direct 全零的空 inode。
- 创建顺序是：写空 inode → 写根目录项 → 更新 root inode 的 size → 注册 VFS。
  `save_inode()` 读整个 inode 表扇区、修改目标 32 B、再整扇区写穿。
- `SYS_VFS_TRUNCATE` 参数是 `a0=槽/a1=新大小`，返回 0/-1；只允许收缩。
  `truncate_file()` 把 size 改成新值，重算 blocks，清掉超出新大小的 direct
  引用并 `save_inode()`；不清零被释放块的数据，也不删除目录项。
- shell 新增 `touch <path>`、`append <path> <text>`、
  `truncate <path> <size>`；`touch` 只用于 `/disk` 下的一层文件。

边界：有普通文件删除和同层重命名，但没有嵌套目录、权限、fsck 和块位图；
块分配靠扫描所有 inode 的 4 个直接块引用，单核且没有并发保护。VFS 仍是平铺
名字表，`/disk` 只是前缀挂载，不是目录树。根目录最多 16 项，VFS 最多 22 个
节点，创建会先受这两个容量限制；`VFS_NAME_MAX=24` 也限制路径长度，
`/disk/<name>` 最多 24 个字符（带前导斜杠时 name 最多 18 个字符），更长的会在
`build_path` 前失败。创建/追加/重命名的元数据写入不是事务：创建可能在写
目录项或 root inode 时失败，追加可能在新块写入后、save_inode 前失败，
重命名可能在目录块写失败后只回滚 VFS；这些路径可能留下孤儿 inode、不可见
目录项或已写但未计入 size 的数据。`truncate` 只收缩，不扩展；`write` 失败也
可能已经写入了前面的块。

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
| 26 | `SYS_FORK` | 无 | 父进程返回子 PID；子进程返回 0；失败 -1 |
| 27 | `SYS_WAIT` | `a0=子 PID（0=任意）`，`a1=退出码指针` | 被回收子 PID；无子/失败 -1 |
| 28 | `SYS_PIPE` | `a0=两个 u32 的用户指针` | 0；失败 -1 |
| 29 | `SYS_DUP` | `a0=fd` | 新 fd；失败 -1 |
| 30 | `SYS_DUP2` | `a0=fd`，`a1=newfd` | newfd；失败 -1 |
| 31 | `SYS_PIPE_COUNT` | 无 | 当前存活 pipe 对象数 |
| 32 | `SYS_KILL` | `a0=pid`，`a1=sig` | 0/-1；sig=0 只探活 |
| 33 | `SYS_SIG_PENDING` | 无 | 当前 pending 位图 |
| 34 | `SYS_SIG_LAST` | 无 | 最近一次收到的信号号 |
| 35 | `SYS_SLEEP` | `a0=ticks` | 0；被唤醒提前返回 |
| 36 | `SYS_PROC_PPID` | `a0=线程槽` | 绑定进程的父 PID；无父 0 |
| 37 | `SYS_SIGACTION` | `a0=sig`，`a1=handler` | 0；非法信号/handler -1 |
| 38 | `SYS_SIGRETURN` | `a0=signal_frame` | 恢复原上下文；非法帧 -1 |
| 39 | `SYS_SIGPROCMASK` | `a0=how`，`a1=mask`，`a2=oldp` | 0；非法 how/oldp -1 |
| 40 | `SYS_SIGSUSPEND` | `a0=mask` | 等到可投递信号后 -1；无效进程 -1 |
| 41 | `SYS_SIGPENDING` | `a0=u32 *set` | 0；空/越界指针或无效进程 -1 |
| 42 | `SYS_SIGWAIT` | `a0=set`，`a1=u32 *sig` | 取到 0；非法集合/指针或被打断 -1 |
| 43 | `SYS_SIGACTION_FLAGS` | `a0=sig`，`a1=handler`，`a2=flags` | 0；接受 `SA_RESTART/SA_ONSTACK`，非法参数 -1 |
| 44 | `SYS_SIGALTSTACK` | `a0=base`，`a1=size`，`a2=oldp` | 0；`base=size=0` 关闭；非法区间/oldp -1 |
| 45 | `SYS_GETPGID` | `a0=pid（0=自己）` | 进程组 ID；非自己或直接子进程 -1 |
| 46 | `SYS_SETPGID` | `a0=pid（0=自己）`，`a1=pgid（0=目标 pid）` | 0；会话组长/跨会话/不存在组 -1 |
| 47 | `SYS_GETSID` | `a0=pid（0=自己）` | 会话 ID；非自己或直接子进程 -1 |
| 48 | `SYS_SETSID` | 无 | 新会话 ID；已是组长 -1 |
| 49 | `SYS_VFS_REMOVE` | `a0=路径` | 0；非 `/disk` 可写普通文件/未挂载/不存在 -1 |
| 50 | `SYS_VFS_RENAME` | `a0=旧路径`，`a1=新路径` | 0；非 `/disk` 普通文件/目标已存在/嵌套路径/未挂载 -1 |
| 51 | `SYS_TCGETPGRP` | `a0=fd` | 控制会话前台组；fd 非 TTY/非控制会话 -1 |
| 52 | `SYS_TCSETPGRP` | `a0=fd`，`a1=pgid` | 0；fd 非 TTY/非控制会话/跨会话组/不存在组/`pgid=0` -1 |

所有用户指针要么落在代码 `0x81000000..0x81004fff`，要么落在用户栈
`0x81006000..0x81007000`；guard 不被接受，路径扫描也遵守同一范围。
`SYS_VFS_CREATE` 只接受 `/disk/<name>` 或 `disk/<name>`，名字不能含 `/`。
`SYS_VFS_APPEND` 由 VFS 以当前 node size 作为 offset 调写回调；
`SYS_VFS_TRUNCATE` 只把文件缩短到新大小，不能扩大。
`SYS_VFS_REMOVE` 删除成功后压缩根目录项、清零 inode 并注销 VFS 节点；旧 fd
仍指向槽但节点已空，后续读写失败。`SYS_VFS_RENAME` 成功后只改目录项名称和
VFS 节点名，inode、数据块、root size 和 inode 表不变；同名返回 0，目标已存在
返回 -1，旧 fd 仍指向同一个节点。`SYS_TCGETPGRP` 只检查 `a0` 当前是 TTY，
返回调用者控制会话的前台组；`SYS_TCSETPGRP` 还要求目标组仍在同会话中，
成功只改终端内存状态；`setsid` 后两者都返回 -1。

P5.0 + F002.1 的 fd 语义：

- 每个进程有固定 8 槽 `struct fd_table`；`process_alloc()` 时由
  `fd_table_init()` 预置 `0/1/2` 为 stdin/stdout/stderr，分别只读、只写、
  只写，类型为 TTY。
- `SYS_OPEN` 取 flags：`0=RDONLY`、`1=WRONLY`、`2=RDWR`；只有带写回调的
  VFS 节点允许 WRONLY/RDWR。打开后 fd 保存节点、offset 和 readable/writable。
  当前表来自 `process_current()->fds`，没有当前进程时返回 -1。
- `SYS_FD_READ/WRITE` 使用并推进每个 fd 自己的 offset；TTY fd 直接走
  `tty_read_line` 或逐字节 UART 输出，VFS fd 走 `vfs_read_node` /
  `vfs_write_node`。`SYS_FD_SEEK` 只允许 `offset <= node->size`。
- `SYS_CLOSE` 释放槽；重复关闭和关闭后读写返回 -1。两个进程的 fd 表互不
  共享槽位和 offset；当前只有 shell 一个用户进程，`exec` 不换进程，所以
  exec 后 PID 和 fd 表都保留。
- `SYS_PIPE` 在同一张表分配读/写端点；`SYS_DUP` 复制到最小空槽，
  `SYS_DUP2` 覆盖目标槽。复制 pipe 端点会递增读写端引用，`SYS_CLOSE` 递减。
  fd 类型现在是 `FREE/VFS/TTY/PIPE`，pipe fd 忽略 offset 和 seek。
- `SYS_FD_READ/WRITE` 对 pipe 走环形缓冲；空且有写端、或满且有读端时，
  syscall 层睡眠重试，用户看不到 `PIPE_WOULD_BLOCK`。写端全关后读返回 0，
  读端全关后写返回 -1。
- `SYS_GETPID` 返回当前进程 PID；`SYS_THREAD_PID` 按线程槽返回绑定的 PID，
  idle 是 0。`ps` 打印 `PID TID PRI TSTATE PSTATE BLK`，`pid` 打印当前 PID。
- `cat` 改为 `open → read 循环 → close`，`write` 改为 `open → seek → write →
  close`；旧的 `SYS_VFS_OPEN/READ/WRITE` 仍保留给 `ls`、`append`、`truncate`，
  不是新代码的推荐入口。


## trap 与调度

`trap.S` 在栈上保存 `x1..x31 / sepc / sstatus`，一帧 144 字节。
`trap_handler()` 处理定时器/软件中断/外部中断和 U-mode `ecall`。
软件中断用 `sip.SSIP` 触发主动 yield/sleep/exit；S-mode `ecall` 留给 SBI。

F003.1 起，每个线程有自己的 4 KiB 内核栈。U-mode 陷入时 `sscratch` 保存内核栈顶，
`trap_entry` 换栈后才分配 frame；S-mode 嵌套陷入继续用当前内核 sp。帧里的
`regs[1]` 是陷入前实际 sp，`pad[1]` 是该线程内核栈顶，U-mode 返回前写回
`sscratch`。这样 `sched_switch()` 切 `satp` 时，内核 C 代码和 trap frame 都在
`0x80000000` 内核大页里，不再借用用户栈。

F002.2 把所有线程状态写入集中到 `set_thread_state()`：线程进入 READY/RUNNING/
BLOCKED/ZOMBIE/STOPPED 时，同时把绑定进程置为对应状态；进入 BLOCKED 时递增
`process->blocks`。`ps` 通过 `SYS_PROC_STATE` 和 `SYS_PROC_BLOCKS` 读取。
TTY 的空队列轮询每 10 ms 阻塞一次，因此 BLK 是 sleep 次数，不是逻辑等待次数。

## 中断

- 定时器用 SBI `set_timer`，QEMU `virt` 时基 10 MHz，10 ms 一次。
- PLIC 用 S-mode context 1，UART0 IRQ 10。
- UART RX 只做输入，行编辑在 `tty.c`。

## 目录原则

`sched`、`trap`、`vm`、`syscall`、`fd`、`pipe`、`tty`、`vfs`、`ramfs`、`fortunafs`、
`block_cache` 文件平铺；`arch/riscv/`、`drivers/`、`user/` 承载明确边界，
各带 README。`mkffs.c` 是 host 生成器，也不新建目录。VFS 目录文件超过三个再拆。

## 后续

F002.1/F002.2/F003.1/F003.2/F003.3/F003.4/F003.5/F003.6/F003.7/F003.8/F003.9/F003.10/F003.11/F003.12/F003.13/F003.14/F003.15/F003.16/F003.17/F003.18 已把 fd 表、进程状态、
每进程页表、`fork/wait`、内核 trap 栈、匿名 pipe、基础重定向、信号 pending、
默认终止、孤儿 reparent、最小用户 handler、屏蔽字、`SIG_IGN` 生成期丢弃、
`sigsuspend`、blocked pending 查询、`sigwait`、`EINTR/SA_RESTART`、备用信号栈、
`SIGSTOP/SIGCONT`、进程组/会话、stdin 文件重定向、无读端 `EPIPE`、
`>>` 追加重定向、普通文件删除、同层重命名、控制终端/前台组和后台 TTY
读写拦截纳入进程管理，`SIGTSTP/SIGTTIN/SIGTTOU` 已按默认停止处理。
F003.22-F003.27 又补了 trap 栈顶修复、`SIGSEGV` 投递、用户栈 guard、五页
代码、wait 的 STOPPED/CONTINUED 事件、后台 `tcsetpgrp` 检查和 shell
`jobs/fg/bg`。下一步补终端行规程 Ctrl-Z、完整 POSIX 作业控制和多段管道；
FortunaFS 的块位图和 fsck 可以独立推进。`exec` 仍从 VFS 的
`/sigtest`、`/pipetest`、`/suspendtest`、`/sigwaittest`、`/restarttest`、
`/altstacktest`、`/stopconttest`、`/pgrptest`、`/unlinktest`、`/renametest`、
`/jobctltest`、`/faulttest`、`/ttictest` 或 `/exec` 装入，shell 退出后不会重启。
