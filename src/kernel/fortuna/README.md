# Fortuna

Fortuna 是目标 RISC-V 32 位的新内核。当前是 P2.2.2 + P4.4 + P5.0 + F002.1 + F002.2 + F003.1 + F003.2 + F003.3 + F003.4 + F003.5 + F003.6 + F003.7 + F003.8 + F003.9 + F003.10 + F003.11 + F003.12 + F003.13 + F003.14 + F003.15 + F003.16 + F003.17 + F003.18 + F003.19 + F003.20 + F003.21 + F003.22 + F003.23 + F003.24 + F003.25 + F003.26 + F003.27 + F003.28：
shell 在 U-mode，`SYS_READ` 阻塞读终端，`SYS_EXEC` 能装入第二个 U-mode 程序；ramfs
仍是第一层，virtio-blk 上的 FortunaFS 作为第二层挂到 `/disk`，支持覆盖写、
创建空文件、追加/扩展和截断，中间隔一层 8 槽写穿块缓存。P5.0 增加了 8 槽
文件描述符表，`cat` 和 `write` 改走 `open/read/write/close`；F002.1 把 fd 表
搬进进程描述符，16 个静态进程槽各自持有 fd 表，U-mode shell 绑定 PID 1，
调度切换时同步当前进程；F002.2 让进程状态跟随线程 READY/RUNNING/BLOCKED/
ZOMBIE，并记录进入 BLOCKED 的累计次数；F003.1 给每个进程独立 Sv32 页表，
接通 `fork`/`wait` 和子进程退出回收，trap frame 与内核 C 栈搬进每线程内核栈；
F003.2 增加 4 个匿名 pipe、`SYS_PIPE/DUP/DUP2`、fd 端点引用计数，以及 shell
的 `a | sink` 管道和 `cmd > path`/`cmd < path` 重定向；F003.3 增加 per-process pending
位图、`SYS_KILL/SIG_PENDING/SIG_LAST`，在返回 U-mode 前按默认动作终止，并用
`SYS_SLEEP` + shell `spawn/kill/wait` 验证。用户代码扩到五页，栈移到
`0x81006000`，代码末尾 `0x81005000..0x81006000` 留作未映射 guard 页；F003.4 增加父进程退出时的直接子进程 reparent、`SYS_PROC_PPID`
和 shell `ppid/orphan`；F003.5 增加最小用户信号 handler，
`SYS_SIGACTION/SYS_SIGRETURN` 和独立 `/sigtest`；F003.6 增加每进程
`sig_blocked` 位图、`SIG_IGN` 和 `SYS_SIGPROCMASK`，被屏蔽信号解除后
在返回 U-mode 时投递；F003.7 增加无读端 pipe 的 `SIGPIPE(13)` 投递和
独立 `/pipetest`；F003.8 增加 `SYS_SIGSUSPEND(40)` 的原子等信号、旧掩码
恢复和独立 `/suspendtest`；F003.9 增加 `SYS_SIGPENDING(41)` 的 blocked
pending 查询；F003.10 增加 `SYS_SIGWAIT(42)` 的等待和原子取走，以及独立
`/sigwaittest`；F003.11 让 `SIG_IGN` 在发送时丢弃并清理已 pending 的同号信号；
F003.12 给阻塞系统调用补 `EINTR(-3)`，新增 `SYS_SIGACTION_FLAGS(43)` 和
`SA_RESTART`，由 `sigreturn` 按信号注册时的 flags 决定返回用户态还是重执行
原 `ecall`，并用独立 `/restarttest` 验收；F003.13 增加 `SYS_SIGALTSTACK(44)`
和 `SA_ONSTACK`，把带该标志的 handler 放到用户栈页内的备用栈上运行，
并用独立 `/altstacktest` 验证备用栈和回退路径；F003.14 增加
`PROCESS_STOPPED`/`THREAD_STOPPED` 和 `SIGSTOP(19)`/`SIGCONT(18)`，`SYS_KILL`
可冻结/恢复目标，SIGCONT 按 handler/DFL 处理，STOPPED 进程也能被 SIGKILL
终止，并用独立 `/stopconttest` 验收；F003.15 增加 `pgid/sid`、四个进程组/
会话 syscall 和 `kill` 的 0/负 PID 组寻址，并用独立 `/pgrptest` 验收；F003.16
增加 shell `cmd < path` 输入重定向，把可读文件 `dup2` 到 fd0，`sink < /README`
可直接从文件读 stdin；F003.17 把无读端 pipe 写的公开返回码从 -1 改为
`EPIPE(-32)`，`SIGPIPE` 被忽略或屏蔽时用户能区分 EPIPE 与普通失败；
F003.18 增加 shell `cmd >> path` 追加重定向和 `FD_APPEND`，`fd_open` 从 EOF
开始写，`dup2` 后 fd1 仍保留 append；F003.19 增加 `SYS_VFS_REMOVE(49)`，
删除 FortunaFS 普通文件时压缩根目录项、清零 inode 并注销 VFS 节点，
`/unlinktest` 验收删除、中间项压缩和同名重建；F003.20 增加
`SYS_VFS_RENAME(50)`，只改同层目录项名称并在原 VFS 槽改节点名，不占新槽、
不改 inode/数据，`/renametest` 验收旧名消失、内容保持、目标冲突和重启持久化；
F003.21 增加控制终端会话与前台进程组状态，PID 1 的会话认领 console，
`SYS_TCGETPGRP(51)`/`SYS_TCSETPGRP(52)` 查询/设置同会话前台组，
`/jobctltest` 验收子组前台切换、跨会话拒绝和 `setsid` 后失去控制终端。
F003.22 修复 U-mode trap 的 `pad[1]` 多加 16 B 导致内核栈顶每次上漂、最终
踩坏 `current_thread` 的问题；F003.23 把 U-mode 的 load/store/instruction
page fault 转成 `SIGSEGV(11)`：默认终止，handler 可捕获，handler 内再次
fault、SIGSEGV 被屏蔽或设为 `SIG_IGN` 时强制终止，`/faulttest` 验收默认
终止和 handler 退出码 77。F003.24 把栈页移到 `0x81005000..0x81006000`，
在代码末尾 `0x81004000..0x81005000` 留一页未映射 guard（F003.26 再各上移
一页）；syscall 用户指针
校验只接受代码页和栈页，拒绝 guard；`/faulttest` 增加踩 guard 的子进程，
验证同样收到 `SIGSEGV`。F003.25 增加 `SIGTSTP(20)`/`SIGTTIN(21)`/`SIGTTOU(22)`，
把这三个信号的默认动作从终止改为停止；后台进程组读控制终端投 `SIGTTIN`、
写控制终端投 `SIGTTOU`，前台进程组不受影响；同时修掉待决 SIGKILL 在
`exit` 系统调用里输给退出码的竞态。`/ttictest` 验收 TTIN 读拦截、TTOU 写
拦截和 TSTP 默认停止。F003.26 把用户代码从四页扩到五页，guard 和栈各上移
一页；F003.28 再扩到六页：当前 guard 为 `0x81006000`，栈为
`0x81007000..0x81008000`。
F003.27 增加 `wait` 的 STOPPED/CONTINUED 事件、`tcsetpgrp` 后台 `SIGTTOU`
检查，以及 shell 4 槽 `jobs/fg/bg` 作业表；`spawn` 的子进程自建组并登记
作业，shell 启动时忽略三个作业控制信号。
F003.28 把 TTY 从固定行规程升级为 Linux asm-generic termios/ioctl：新增
`SYS_IOCTL(53)`、`struct termios/winsize` 和 `TCGETS/TCSETS/TCSETSW/TCSETSF/
TCSBRK/TCXONC/TCFLSH/TIOCEXCL/TIOCNXCL/TIOCSCTTY/TIOCGPGRP/TIOCSPGRP/
TIOCOUTQ/TIOCSTI/TIOCGWINSZ/TIOCSWINSZ`；canonical/raw 双模式、`VMIN/VTIME`、
完整输入/输出转换、`ECHOE/ECHOK/ECHOCTL/ECHOPRT/ECHOKE/PENDIN`、
`ONOCR/ONLRET/OLCUC/XCASE/OFILL/OFDEL`、`IMAXBEL/IXOFF`、BREAK
(`IGNBRK/BRKINT/PARMRK`)、`SIGQUIT/SIGWINCH`、`TOSTOP` 和 UTF-8 码点编辑；
窗口尺寸驱动横向滚动。canonical read 像 Linux 一样把行终止符交给调用者，
`VEOF` 在非空行上提交不带换行的部分记录；Tab 按 8 列制表位展开。shell 增加
`stty`、512 B 行缓冲、前台命令 `WUNTRACED` 回收和重复 Ctrl-Z 作业复用；
用户代码扩到六页以容纳新增 shell。

## 已接通

- OpenSBI 引导，内核在 S-mode、`0x80200000`；Sv32 + U-mode + 系统调用。
- 固件只用一条 `sbi_set_timer`（`sbi.h`，调用点在 `trap.c:94` 与 `trap.c:313`）；
  console 由 `drivers/uart.c` 直接写 16550 的 THR，不走 SBI。Renode 路径用
  `arch/riscv/renode/fortuna-mmode.S`（344 B）替代 OpenSBI：设 `medeleg/mideleg/
  PMP/mcounteren` 后 `mret` 到 S-mode，并把 timer ecall 转成 SSIP 节拍。
- `trap.S` 保存 `x1..x31 / sepc / sstatus`；每个线程有独立 4 KiB 内核栈，
  U-mode 陷入经 `sscratch` 换栈，trap frame 不再放用户栈；定时器、软件中断、
  PLIC 外部中断可用。U-mode 的 load/store/instruction page fault 现在按
  `SIGSEGV` 投递，S-mode 页错误仍然 panic。
- `sched.c` 提供 8 个线程槽、32 级优先级、10 ms 定时抢占、定时阻塞和 idle。
- `../common/geometry` 提供 Q16.16 定点 `LINE`/`ARC` 与 100 Hz
  `path_step()`；`../common/motion` 把目标转成路径，`../common/control_proto`
  负责 goal/status 编解码。App 启动后由 100 Hz 控制线程推进路径，串口只输出
  日志。`drivers/virtio_net.c` + `net/net.c` 提供最小 ARP/IPv4/UDP，
  控制端口 `5556`，静态 `10.0.2.15/24`。
- `user/shell.c` 链接在 `0x81000000`，运行 U-mode shell；提示符 `fortuna> `。
  用户代码六页、栈一页，代码与栈之间的 guard 页不映射；每个进程映射到独立物理页。
- `SYS_READ` 阻塞等待终端行；`SYS_WRITE` 输出；`SYS_EXIT` 记录退出码并退出线程。
- `SYS_EXEC` 接受 `FEXE` 头的平铺镜像，把正文拷到当前进程的用户代码页
  `0x81000004`，重新设置 trap frame 后返回 U-mode。
- `user/lib.h` 是最小用户库，只含 syscall 包装，不链接 libc。
- syscall 还提供 VFS 枚举/读取/覆盖写/创建/追加/截断/删除、块缓存计数、tick 和
  线程槽查询。
- `fd.c` 提供 8 槽文件描述符表：`0/1/2` 预置为 stdin/stdout/stderr，
  其余槽用 `SYS_OPEN` 绑定 VFS 节点，或用 `SYS_PIPE` 绑定匿名管道端点；
  每个 fd 保存节点、offset、读写权限。`SYS_FD_READ/WRITE` 推进文件 offset，
  `SYS_FD_SEEK` 只允许在文件大小内定位；`SYS_DUP/DUP2` 复制端点并递增
  pipe 引用计数。
- `pipe.c` 提供 4 个 64 B 环形缓冲匿名管道；读空且仍有写端时返回
  `PIPE_WOULD_BLOCK`，syscall 层每 10 ms 睡眠重试；写满或读端全关时同理。
  写端全关后读返回 0，读端全关后写返回 -1。
- `process.c` 提供 16 个静态进程描述符；每个进程持有 `struct fd_table`、
  绑定线程和一份 `struct vm_space`。U-mode shell 启动时分配 PID 1、置 READY
  并绑定线程；`sched_switch()` 切到带进程的线程时更新 current process，
  切到 idle 时清空。F002.2 在调度器的线程状态切换点同步进程状态，`blocks`
  记录进入 BLOCKED 的累计次数；`SYS_GETPID` 返回当前 PID，
  `SYS_THREAD_PID` 返回线程槽绑定的 PID，`SYS_PROC_STATE/SYS_PROC_BLOCKS`
  读进程状态和阻塞计数。
- F003.1 的 `vm.c` 为 16 个进程槽静态分配根页表、二级页表、六页用户代码和
  一页用户栈；代码与栈之间留一页 guard，不分配物理页。`SYS_FORK` 深拷贝父进程七页用户页和 fd 表，建立子进程与子线程；
  父进程返回子 PID，子进程返回 0。`SYS_WAIT(pid, code_ptr)` 阻塞等待子进程，
  回收线程槽、页表和 PCB，并把退出码写回用户指针；`SYS_EXIT` 保存退出码，
  有父进程等待时唤醒父进程。
- F003.2 的 `fd.c` 把 pipe 端点和普通 fd 放在同一张 8 槽表：
  `fd_pipe()` 分配读/写端点，`fd_dup/fd_dup2()` 复制端点，`fd_table_clone()`
  为 fork 出的子进程递增 pipe 引用计数。`SYS_EXIT` 在进入 ZOMBIE 前关闭
  当前 fd 表，保证管道写端及时关闭、父进程能读到 EOF；`process_clear()`
  也会释放残留端点。
- `process.c` 为每个进程保存 `pending` 位图和 `last_sig`。F003.3 的
  `SYS_KILL(pid, sig)` 只允许给自己或直接子进程发 1..31 号信号；目标处于
  BLOCKED 时唤醒。`trap.c` 在返回 U-mode 前取 pending：有 handler 时构造用户
  signal frame 跳 handler；无 handler 的 SIGCHLD 忽略，SIGTSTP/SIGTTIN/
  SIGTTOU 默认停止，其余按默认动作终止，退出码为 `0x80000000 | sig`。F003.5 增加 `SYS_SIGACTION(37)` /
  `SYS_SIGRETURN(38)`：`SIGKILL/SIGSTOP` 不允许注册，`SIGKILL` 永远默认终止，
  `in_handler` 内其他信号延迟到 `sigreturn` 后。`fork` 继承 handler 表，`exec`
  清空。F003.6 增加 `sig_blocked` 和 `SIG_IGN`、`SYS_SIGPROCMASK(39)`：
  `SIGKILL/SIGSTOP` 位被强制清掉，被屏蔽信号留在 pending，解除后下一次
  返回 U-mode 投递；`fork` 复制掩码，`exec` 保留掩码。子进程退出会给父进程
  置 SIGCHLD，`SYS_WAIT` 回收后清掉。F003.7 让 `pipe_write` 在无读端时返回
  `PIPE_NO_READER`；F003.17 把该码定为公开 `EPIPE(-32)`，`SYS_FD_WRITE` 给
  当前进程置 `SIGPIPE(13)` 后把 -32 返回用户，默认动作终止；F003.11 后被
  忽略的 SIGPIPE 不进入 pending。F003.8 增加
  `SYS_SIGSUSPEND(40)`：保存旧掩码、原子替换、按 tick 等待可投递信号、
  恢复旧掩码并返回 -1；`SIG_IGN` 和默认忽略的 SIGCHLD 先清 pending，不打断
  等待；F003.11 后 ignored 不进入 pending。F003.9 增加
  `SYS_SIGPENDING(41)`：把 `pending & sig_blocked` 写到
  用户栈 `u32`，成功 0，空/越界指针或无效进程 -1；只读、不消费信号。
  F003.10 增加 `SYS_SIGWAIT(42)`：`set` 必须全部被屏蔽，内核等待
  `pending & set`，用 `process_signal_take()` 取走最低信号位并把信号号写到
  用户栈 `u32`，返回 0；屏蔽字不变，handler 不运行。其他可投递信号先返回 -1。
  F003.11 让 `SIG_IGN` 在 `process_signal_send` 中直接丢弃并记录 `last_sig`；
  `sigaction` 改成 `SIG_IGN` 时清掉同号 pending。blocked ignored 信号不再
  出现在 `SIGPENDING`，也不会被 `SIGWAIT` 取走。
- F003.12 在每个进程保存 `sig_flags[32]`、`active_sig` 和
  `restart_pc/restart_a0`。`SYS_SIGACTION_FLAGS(43)` 在原有 handler 上增加
  `SA_RESTART(1)`；旧 `SYS_SIGACTION(37)` 等价 flags=0。`trap_handler` 在
  `ecall` 前把原始 `a0` 存进 `frame->pad[0]`；`sys_fd_read/write`（仅已经
  `PIPE_WOULD_BLOCK`）、`sys_wait`（先回收 ZOMBIE）、`sys_sleep` 和
  `tty_read_line`（队列为空）在发现可投递信号时返回 `-3`。`deliver_handler`
  把重入点和原始 `a0` 写进 148 B 用户信号帧；`sys_sigreturn` 若该信号 flags
  带 `SA_RESTART`，把 `sepc` 指回 `ecall`、恢复原始 `a0` 重执行，否则保留
  `-3`。`SIGKILL` 即使在 handler 中也会打断阻塞调用。独立 `/restarttest`
  用 `SIGCHLD` 打断 pipe read：flags=0 得 `-3` 后第二次读到 EOF，`SA_RESTART`
  下同一次 read 自动重启后读 EOF，handler 只运行一次。
- F003.13 在每个进程保存 `sig_alt_base/size/valid/active`，新增
  `SYS_SIGALTSTACK(44)` 和 `SA_ONSTACK(2)`。`base=size=0` 关闭备用栈；
  非空区间必须 16 B 对齐、至少 256 B，并完全落在唯一可写用户栈页
  `0x81007000..0x81008000` 内；handler 运行期间拒绝修改。`deliver_handler`
  在信号带 `SA_ONSTACK` 且备用栈有效时把 148 B 用户信号帧放到
  `base+size` 顶部，否则退回原用户栈；`sigreturn` 恢复原 `sp` 后回到原栈。
  `fork` 复制区间但子进程 `active=0`，`exec` 清空。独立 `/altstacktest`
  验证备用栈 handler、`oldp` 回写和禁用后的普通栈回退。
- F003.14 增加 `PROCESS_STOPPED` 和 `THREAD_STOPPED`。`SYS_KILL` 接受
  `SIGSTOP(19)`：从 READY/RUNNING/BLOCKED 冻结目标、清理 STOPPED 的 pending
  位并立即让调度器切走；`SIGCONT(18)` 把 STOPPED 线程放回 READY，随后按
  注册动作处理（DFL/IGN 忽略，handler 正常执行）；`SIGKILL` 对 STOPPED
  进程先解冻再投递，避免停住的进程无法被杀死。`ps` 的 TSTATE/PSTATE 增加
  `STOPPED`。独立 `/stopconttest` 用父进程停/续子进程，检查 PSTATE 6、
  SIGCONT handler 和 STOPPED 状态下 SIGKILL 的退出码 `0x80000009`。
- F003.15 给 `struct process` 增加 `pgid/sid`。`process_alloc()` 把新进程的
  组和会话都设成自己的 PID，`SYS_FORK` 覆盖为父进程的 `pgid/sid`；`exec`
  保留组和会话。`SYS_GETPGID(45)`/`SYS_GETSID(47)` 用 `a0=0` 查询自己，
  也允许查询直接子进程；`SYS_SETPGID(46)` 只允许自己或直接子进程，组必须
  已存在且同会话，或等于目标 PID 以新建组，会话组长拒绝改组；
  `SYS_SETSID(48)` 拒绝已是组长的进程，成功后 `sid=pgid=pid`。`SYS_KILL`
  改为按 PID 符号寻址：`pid>0` 单进程、`pid==0` 当前组、`pid<0` 组 `-pid`；
  组发送要求同会话，逐个投递所有非 ZOMBIE 成员，`SIGSTOP/SIGCONT/SIGKILL`
  仍走既有的停/续/杀路径。没有 `-1 表示所有进程`的扩展语义。独立
  `/pgrptest` 验证 fork 继承、自建组、加入组、`setsid`、跨会话组发送被拒，
  以及整组 STOP/CONT/KILL。
- F003.23 在 `trap.c` 识别 `scause=12/13/15`。S-mode 页错误继续
  `panic_code`；U-mode 页错误打印 `scause/code/stval/sepc/pid/tid`，然后
  投递 `SIGSEGV(11)`。默认动作终止并把退出码设为 `0x8000000b`，handler
  可捕获；handler 运行中再次 fault、SIGSEGV 被屏蔽或设为 `SIG_IGN` 时，
  直接按默认动作终止，避免故障指令无限重入。`process_sigaction_flags()`
  拒绝把 SIGSEGV 设为 `SIG_IGN`。
- F003.25 增加 `SIGTSTP(20)`/`SIGTTIN(21)`/`SIGTTOU(22)`，三者默认动作是
  `PROCESS_STOPPED`，`SIG_IGN` 仍可忽略，用户 handler 仍可捕获。`tty.c` 按
  `sid`/`pgid` 判断控制终端前台组：后台组读 fd0 或 `SYS_READ` 时投
  `SIGTTIN`，写 fd1/fd2 或 `SYS_WRITE` 时投 `SIGTTOU`，前台组和没有控制
  终端的会话照常读写。`sys_read`/`sys_write`/`sys_fd_read`/`sys_fd_write`
  在这两种情况下返回 `-3`，由返回 U-mode 前的投递把进程停住。trap 入口在
  执行 `ecall` 前先处理待决 `SIGKILL`，避免从 STOPPED 恢复的进程先调用
  `exit` 而把死亡信号输给退出码。独立 `/ttictest` 验收 TTIN 读、TTOU 写和
  TSTP 默认停止。
- F003.27 给 `SYS_WAIT` 的 `a2` 增加 `WUNTRACED(1)`/`WCONTINUED(2)`：停止
  事件码是 `0x40000000|sig`，恢复事件码是 `0x20000000`；进程新增
  `stop_sig`/`continued`，报告后清零，恢复时清掉未报告的停止。默认动作的
  `SIGTSTP/SIGTTIN/SIGTTOU` 和 `SIGSTOP` 在发送点直接停住，避免从 STOPPED
  恢复后 pending 已清、重复 TSTP 不再生效。`tcsetpgrp` 检查调用者是否在
  前台：不在前台且 SIGTTOU 未忽略/未屏蔽时投 `SIGTTOU` 并返回 -3。shell
  用栈上 4 槽作业表管理 `spawn` 出的独立进程组，提供 `jobs/fg/bg`。
- F003.4 的 `process_reparent_orphans()` 在 `SYS_EXIT` 和信号默认终止路径把
  直接子进程移到 PID 1；PID 1 自己退出/不可用时父指针清 0。`SYS_PROC_PPID(36)`
  按线程槽返回父 PID。`SYS_SLEEP` 进入阻塞前检查会终止的 pending，`SYS_WAIT` 用
  1 tick 重查兜住丢唤醒窗口。
- `tty.c` 是 canonical（行缓冲）行规程：维护编辑行、4 行输入队列、回显、
  光标、8 条历史、kill/yank 缓冲和 Ctrl-C/Ctrl-D/Ctrl-Z；F003.21 增加
  控制终端会话和前台进程组状态，PID 1 的会话在启动时认领 console，子会话
  只能查询/设置本会话的前台组。F003.25 增加后台组读写拦截和
  `SIGTTIN/SIGTTOU/SIGTSTP` 默认停止。
  - 光标：左右方向键、Home/End、Delete、Insert；插入/覆盖、行中退格/删除。
  - readline 常用键：Ctrl-A/E/B/F 行首/行尾/左/右，Ctrl-K/U/W 删到行尾/
    行首/前一个词，Ctrl-Y 粘贴最后一次 kill，Ctrl-P/N 和上下方向键翻历史，
    Ctrl-L 清屏重画，Ctrl-C 中断当前行，Ctrl-D 空行返回 EOF。
  - `tty_write()` 记录控制台最后一行可见文本，shell 不需要注册 prompt；
    `SYS_READ` 仍只在整行就绪时返回，用户态看到的接口和 Linux canonical
    read 一致。`exit` 和 Ctrl-D 都退出 shell。
  - 边界：没有 termios/ioctl、UTF-8 宽字符、Tab 补全、横向滚动和自动换行
    重画；Tab 只响铃，不插入空格。Ctrl-Z 只负责向前台进程组投递 SIGTSTP，
    shell 的任意前台命令停止回收还未全部接入 `WUNTRACED`。
- `vfs.c` + `ramfs.c`：23 个静态节点；ramfs 注册十七个 `.rodata` 文件。
- `fortunafs.c`：解析 virtio-blk 上的 FortunaFS v1 镜像，把根目录条目
  以 `disk/<name>` 形式注册到 VFS；文件按 512 字节块从磁盘按需读取，
  允许在既有文件大小内按 offset 覆盖写；P4.4 增加空文件创建、追加/扩展、
  截断，以及 inode 和根目录回写；F003.19 增加普通文件删除、目录项压缩和
  inode 清零；F003.20 增加同层重命名，原地改目录项名称和 VFS 节点名，
  inode、数据块、root size 和 inode 表不变。
- `block_cache.c`：8 个 512 字节槽，读缓存、写穿；`cache` 命令读命中/缺失/
  写次数，块大小固定 512 B。
- `drivers/virtio_blk.c`：扫描 `0x10001000 + i*0x1000` 的 MMIO 槽，兼容
  legacy（version 1）和 modern（version 2）；8 项 split queue，轮询 used ring，
  单次读或写 512 字节扇区，超时返回错误。

## 平台前提

S-mode 以上的内核与平台无关。换板要提供的只有四项，每项都只用在一处：

| 需要 | QEMU virt | 内核里用在哪 |
| --- | --- | --- |
| RAM 起点 | `0x80000000` | `arch/riscv/linker.ld`、`vm.c` |
| 串口 | 16550 @ `0x10000000`，IRQ 10 | `drivers/uart.c`、`drivers/plic.c` |
| 中断控制器 | PLIC @ `0x0c000000`，S context 1 | `drivers/plic.c` |
| 定时器 | `rdtime` + `sbi_set_timer` | `trap.c` |

移植就是替换这四行——板级常量、串口驱动、定时器源、中断控制器；调度、虚拟内存、
VFS 和 syscall 层不动。任何具备 S-mode 与 Sv32 的 RV32 核，只要按目标板的
内存图重新链接，就能跑这份内核。

## 构建

```bash
make          # RV32 S-mode + U-mode 内核
make test     # process/fd/tty/vfs/geometry/goal/motion/libc/sched host 单测
make run      # OpenSBI + QEMU virt，无块设备；Ctrl-A/Ctrl-K 等直接给 shell
make disk     # mkffs 生成 1 MiB FortunaFS build/rv32/disk.img
make run-disk # QEMU + virtio-blk，挂上面的 disk.img
```

`make run` 等价于：

```bash
qemu-system-riscv32 -machine virt -m 128M -nographic -monitor none -bios default \
  -kernel build/rv32/kernel.elf
```

`make run-disk` 额外加：

```bash
-drive file=build/rv32/disk.img,if=none,format=raw,id=hd0 \
-device virtio-blk-device,drive=hd0
```

网络控制用 `ops/scripts/kernel/run-qemu-app.ps1 -SerialPort 5555 -UdpPort 5556`
（或 WSL 的 `run-qemu-app.sh`）。它额外加：

```bash
-netdev user,id=n0,hostfwd=udp:127.0.0.1:5556-:5556 \
-device virtio-net-device,netdev=n0
```

guest 固定 `10.0.2.15/24`、网关 `10.0.2.2`，UDP 控制端口 `5556`；宿主用
`ops/scripts/kernel/udp_goal_smoke.py` 发 goal。串口只输出日志，不再接受控制命令。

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
fork    fork a child, wait for it, print exit code and stack isolation
spawn   fork a sleeping child, assign a job, print pid and job
jobs    update and list the four-slot job table
fg      bring a job to the foreground: fg <job>
bg      resume a stopped job: bg <job>
kill    send a signal: kill <pid> [sig], default 15
wait    reap a zombie child: wait <pid>
sig     print pending mask and last signal
ppid    print parent pid: ppid [pid]
orphan  fork a child that leaves a sleeping grandchild
        orphan [child-sig] kills the child instead of exit
sink    copy stdin fd0 to stdout fd1
a | b   one anonymous pipe; b must be sink
cmd > p, cmd < p redirect stdout/stdin
ls      list ramfs and disk files
cat     print a file
write   overwrite bytes: write <path> [@offset] <text>
cache   print block cache counters and live pipe count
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

F003.1 的 `fork` 命令：

```text
fortuna> fork
parent: forked 2
child: pid 2
parent: wait pid 2 code 7 stack isolated
fortuna> ps
PID TID PRI TSTATE PSTATE BLK
0 0 0 READY UNUSED 0
1 1 7 RUNNING RUNNING 195
```

父进程打印子 PID 后阻塞 `SYS_WAIT`；子进程打印自己的 PID，退出码为 7。
`stack isolated` 来自父子各写一个栈上 guard 后父进程复查，说明栈页
已复制而不是共享。回收后 `ps` 只剩 idle 和 shell，子线程槽、页表和 PCB 都已
释放。BLK 仍包含 TTY 10 ms 轮询和 wait 睡眠的次数，不是逻辑等待次数。

F003.2 的管道和重定向：

```text
fortuna> cat /README | sink
This image has no block device yet.
Files live in kernel .rodata via ramfs.
pipe: pid 2 code 0
fortuna> cache
cache hits 4 misses 3 writes 0 pipes 0
fortuna> cat /README > /disk/hello.txt
redirect: fd1 -> /disk/hello.txt
fortuna> echo AFTER-REDIRECT
AFTER-REDIRECT
fortuna> sink < /README
This image has no block device yet.
Files live in kernel .rodata via ramfs.
redirect: fd0 <- /README
fortuna> echo AFTER-INPUT
AFTER-INPUT
```

`|` 只支持一个管道，右侧必须是 `sink`：父进程先 `fork`，子进程关闭读端、
把写端 `dup2` 到 fd1 后执行左侧命令；父进程关闭写端、把读端 `dup2` 到 fd0，
执行 `sink` 读到 EOF，再 `wait` 子进程。`cat /README` 有 76 B，超过 64 B
管道容量，因此同时验证了写满阻塞和父进程读取后的唤醒。`> path` 先把 stdout
`dup` 到临时 fd，再把可写文件 `dup2` 到 fd1，命令结束后恢复 stdout；只对
已有可写文件有效，不清空文件尾部。`< path` 保存 fd0，用 `FD_RDONLY` 打开已有
可读文件并 `dup2` 到 fd0，命令结束后恢复终端 stdin；`sink` 从 fd0 读到 EOF，
因此无需把路径当参数。`cache` 的 `pipes` 来自
`SYS_PIPE_COUNT`，两次管道后回到 0，说明端点引用已释放。

F003.3 的信号默认终止：

```text
fortuna> spawn
spawn: pid 2 job 1
fortuna> ps
2 2 7 BLOCKED BLOCKED 1
fortuna> kill 2 15
kill: pid 2 sig 15
fortuna> wait 2
wait: pid 2 code 2147483663 sig 15
fortuna> sig
sig: pending 0 last 17
```

`spawn` 的 child 以 120 次 `SYS_SLEEP(10)` 分段睡约 1200 tick，然后阻塞；
F003.27 起 child 还自建进程组并登记到 4 槽作业表。`kill` 只允许父进程向自己的
直接子进程发信号，目标 BLOCKED 时被唤醒。子进程在返回 U-mode 前看到
pending SIGTERM，按默认动作终止，`exit_code=0x8000000f`，父进程 `wait` 解码
出 `sig 15`。子进程退出会给父进程置 SIGCHLD，`wait` 回收时清掉，所以
`pending` 回到 0；`last 17` 是刚处理过的 SIGCHLD。这一段只验证 F003.3
默认动作；F003.5/F003.6 的用户 handler、屏蔽字和 `SIG_IGN` 见下文 `/sigtest`。

F003.27 的 shell 作业控制：

```text
fortuna> spawn
spawn: pid 2 job 1
fortuna> jobs
1 pid 2 running
fortuna> kill 2 19
1 stopped
fortuna> bg 1
bg: resumed
fortuna> jobs
1 pid 2 running
fortuna> fg 1
fg: done
fortuna> jobs
jobs: none
```

shell 启动时把 SIGTTOU/SIGTTIN/SIGTSTP 设为 `SIG_IGN`，`spawn` 的子进程
恢复默认动作并自建组。`jobs` 轮询 PSTATE，ZOMBIE 就地 `wait` 并释放槽；
`fg` 切前台、必要时 SIGCONT、等停止或退出后收回终端；`bg` 只恢复停止作业。
第 5 个并发作业报 `spawn: job table full`。本轮实跑看到 stopped 作业 `fg`
后继续到退出的 `fg: done`；`fg: stopped` 分支没有在 shell 里复现，STOPPED
返回码由 `/stopconttest` 和 `/jobctltest` 验证。

F003.4 的孤儿 reparent：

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
```

`orphan` 的 child 先 fork 出孙进程，再用匿名 pipe 通知父进程；父进程可以
让 child 正常 `exit(0)`，也可以 `kill(child, 15)`。两条路径都会把孙进程的
`parent` 移到 PID 1，父进程 `wait` 掉 child 后按 `ppid==1` 找到孙进程，
发 SIGINT 并 `wait`，退出码为 `0x80000002`。`ppid 1` 说明 shell 自己是
根进程；最后 `ps` 只剩 idle 和 shell，管道对象也回到 0。

F003.5/F003.6/F003.9 的用户信号 handler、屏蔽字、`SIG_IGN` 和 pending 查询：

```text
fortuna> exec /sigtest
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

`SIG_IGN` 阶段用 SIGTERM 验证忽略后不终止；block 阶段屏蔽 SIGINT 后
`kill` 只置 pending，`SIG_UNBLOCK` 返回 U-mode 时 handler 才运行；
`pending PASS` 是 F003.9 的 `SYS_SIGPENDING` 检查，先拒绝空指针，再从栈上
读回屏蔽中的 SIGINT 位。最后两段是 F003.5 的 SIGINT 延迟投递和 SIGCHLD
handler。handler 必须 `user_sigreturn(frame)`，直接 `ret` 会跳到 0。

F003.12 的 EINTR 与 `SA_RESTART` 用独立 `/restarttest` 验收；另起一轮启动：

```text
fortuna> exec /restarttest
restarttest: start
restarttest: handler
restarttest: EINTR PASS
restarttest: handler
restarttest: SA_RESTART PASS
restarttest: PASS
```

父进程在 pipe read 上阻塞，子进程睡 5 tick 后关闭写端并退出，内核向父进程
投递 `SIGCHLD`。flags=0 时第一次 read 返回 -3、handler 运行一次，第二次 read
读到 EOF 0；`SA_RESTART` 时同一个 read 在 handler 返回后自动重执行并读到 0。
每段只打印一次 `restarttest: handler`，说明没有重复投递。

F003.13 的备用信号栈用独立 `/altstacktest` 验收；另起一轮启动：

```text
fortuna> exec /altstacktest
altstack: start
altstack: config PASS
altstack: handler on alt
altstack: alt PASS
altstack: handler normal
altstack: fallback PASS
altstack: PASS
```

程序把 `SIGINT` handler 注册为 `SA_ONSTACK`，配置 `0x81007000 + 0x800`
备用栈；handler 通过信号帧地址判断自己是否落在备用栈区间，并把
`sigreturn` 恢复的 `a0` 写成不同标记。关闭备用栈后再次发 `SIGINT`，handler
必须回退普通栈；`oldp` 同时验证旧区间为 `base=0x81007000, size=0x800`。

F003.14 的停/续用独立 `/stopconttest` 验收；另起一轮启动：

```text
fortuna> exec /stopconttest
stopconttest: start
stopconttest: child running
stopconttest: stopped PASS
stopconttest: child SIGCONT handler
stopconttest: cont PASS
stopconttest: kill stopped PASS
stopconttest: PASS
```

父进程先等子进程装好 SIGCONT handler，再 `kill(pid,SIGSTOP)`；3 tick 后
按线程槽读 PSTATE，必须为 6。`kill(pid,SIGCONT)` 后 PSTATE 不再是 6，
子进程的 SIGCONT handler 打印一行。随后再停一次并 `kill(pid,SIGKILL)`，
`wait` 得到退出码 `0x80000009`。

F003.15 的进程组/会话用独立 `/pgrptest` 验收；另起一轮启动：

```text
fortuna> exec /pgrptest
pgrptest: start
pgrptest: group IDs PASS
pgrptest: group stop PASS
pgrptest: group cont PASS
pgrptest: session isolation PASS
pgrptest: group kill PASS
pgrptest: PASS
```

父进程先 fork A，A 用 `setpgid(0,0)` 自建组；再 fork C，C 用 `setsid()`
新建会话；最后 fork B，B 用 `setpgid(0,A_pid)` 加入 A 的组。父子通过
pipe 同步，父进程确认 A/B 的 `pgid` 都是 A、`sid` 都是 1，C 的 `pgid/sid`
都是 C，且 C 作为会话组长调 `setpgid` 失败。`kill(-A,SIGSTOP)` 后 A/B 的
PSTATE 都是 6、C 不受影响；`SIGCONT` 后 A/B 恢复。`kill(-C,SIGKILL)` 在
父进程的会话里必须返回 -1；`kill(-A,SIGKILL)` 后 `wait` A/B 都得到
`0x80000009`，最后单独 SIGKILL C。

F003.16 的输入重定向直接用 shell 验收：

```text
fortuna> sink < /README
This image has no block device yet.
Files live in kernel .rodata via ramfs.
redirect: fd0 <- /README
fortuna> sink < /missing
redirect: not readable: /missing
```

`run_redirect` 保存 fd0、以 `FD_RDONLY` 打开目标、`dup2` 到 fd0，命令结束后
恢复终端。`sink` 从 fd0 读到 EOF，所以能验证 stdin 已变成文件；`cat` 自己
打开路径，不用 fd0，不能作为 `<` 的验收。`make test` 的
`test_input_redirect()` 在 host 上覆盖同一 fd 序列：保存 fd0、打开 `/ro`、
`dup2`、读到 A/B/C/D/EOF、恢复 TTY。

F003.18 的 `>>` 用同一台带盘 QEMU 验收：

```text
fortuna> echo APPEND-MARK >> /disk/hello.txt
redirect: fd1 >> /disk/hello.txt
fortuna> ls
/disk/hello.txt  1005 bytes
fortuna> cat /disk/hello.txt
...
APPEND-MARK
```

`run_redirect` 用 `FD_WRONLY|FD_APPEND` 打开，`fd_open` 把 offset 设到 EOF；
`dup2(fd,1)` 后 `entry_copy` 复制 append 标志，`echo` 的每个写调用都走
`vfs_append_node`，文件从 991 B 增到 1,005 B。`echo X >> /README` 在无盘
启动下打印 `redirect: not writable: /README`。host `test_open_append` 覆盖
offset、连续追加、非法组合和 append fd 被 `dup2` 后仍追加。

F003.19 的删除用独立 `/unlinktest` 验收；带盘运行：

```text
fortuna> exec /unlinktest
unlinktest: start
unlinktest: pair PASS
unlinktest: remove PASS
unlinktest: finish PASS
```

程序先创建两个临时文件并各写 4 B，删 A 后 A 不可打开、B 仍能读到 `BBBB`，
验证中间 32 B 目录项前移；再删 B。随后对 `unlink.txt` 做创建/追加/删除/
同名重建/再删除。开头还检查 `remove("/disk")`、`remove("/README")` 和
不存在路径返回非 0。`ls` 不再列出临时文件，重启 QEMU 后也不复活。无盘运行
在 `unlinktest: pair create FAIL` 结束，没有 panic。

F003.20 的重命名用独立 `/renametest` 验收；带盘运行：

```text
fortuna> exec /renametest
renametest: start
renametest: pair PASS
renametest: persist PASS
renametest: finish PASS
```

程序把 `rename_a.txt` 的 `AAAA` 改成 `rename_b.txt`，旧名不可打开、新名仍
可读，追加 `BB` 后内容为 `AAAABB`；同名返回 0，目标已存在时拒绝且源文件
保持可读，删除目标后再次改名成功。最后把 4 B `KEEP` 改成
`/disk/rename_final.txt` 留在盘上。重启后 `ls` 为 5 个磁盘文件，`cat` 仍是
`KEEP`。无盘运行在 `renametest: create FAIL` 结束，没有 panic。改名不改变
inode、数据块、根目录大小，也不额外占用 VFS 槽；目标已存在、目录、ramfs
文件和嵌套路径都返回 -1。

F003.21 的控制终端与前台组用独立 `/jobctltest` 验收；带盘和无盘输出相同：

```text
fortuna> exec /jobctltest
jobctltest: start
jobctltest: query PASS
jobctltest: child foreground PASS
jobctltest: bg SIGTTOU PASS
jobctltest: bg blocked PASS
jobctltest: session PASS
jobctltest: finish PASS
```

程序先确认 fd0/fd2 查询到的前台组等于 shell 的 `pgid`，`tcsetpgrp(0,自己)`
成功；越界 fd、pipe fd、关闭后的原 fd0、`pgid=0` 和不存在的 9999 都返回
-1。随后 fork 一个
子进程，子进程 `setpgid(0,0)` 自建组，父进程用 `tcsetpgrp(0,子 pid)` 把前台
组切到子组，子进程通过 pipe 收到放行信号后查询到自己的组，父进程再切回自己。
第二个子进程 `setsid()` 后 `tcgetpgrp(0)` 和 `tcsetpgrp(0,自己的 sid)` 都返回
-1，父进程也无法把前台组切到该子会话的组。前台组只在控制会话内有效。
F003.27 的两条后台用例：后台子进程用默认 SIGTTOU 调 `tcsetpgrp` 时停住，
前台组不变，父进程 SIGKILL 后 wait 得 `0x80000009`；子进程屏蔽 TTOU 后同一
调用成功并切前台组，父进程读回确认后切回，子进程正常退出。F003.25 用独立
`/ttictest` 验收后台读写拦截和 TSTP 默认停止：

```text
fortuna> exec /ttictest
ttictest: start
ttictest: TTIN PASS
ttictest: TTOU PASS
ttictest: TSTP PASS
ttictest: PASS
```

TTIN 子进程自建组后读 fd0，内核投 `SIGTTIN` 并按默认动作停住；父进程按线程槽
看到 PSTATE=6 后 `SIGKILL`，`wait` 得到 `0x80000009`。TTOU 子进程自建组后写
fd1，第一次返回 -3 并停住；父进程切前台组、`SIGCONT`，子进程重试写成功后
通过 pipe 回报，父进程再切回自己的前台组。TSTP 子进程由父进程 `kill(20)`
停住，`SIGCONT` 后 `SIGTERM` 终止，`wait` 得到 `0x8000000f`。三个默认动作都
走 `PROCESS_STOPPED`，不是终止；`SIG_IGN` 或用户 handler 仍按原语义处理。

F003.23/F003.24 的 U-mode 页错误和 guard 用独立 `/faulttest` 验收；另起一轮启动：

```text
fortuna> exec /faulttest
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

三个子进程：第一个访问栈上方的未映射 `0x81008000`，没有 handler，内核打印
`scause=13 / stval=0x81008000 / pid=2` 后按默认动作终止，父进程 `wait` 得到
`0x8000000b`（`sig 11`）；第二个访问代码和栈之间的 guard `0x81005000`，同样
默认终止，验证 guard 页确实未映射；第三个先注册 `SIGSEGV` handler，再访问
`0x81008000`，handler 打印 `faulttest: handler` 后 `exit(77)`，父进程得到 77。
`SIGSEGV` 不能设为 `SIG_IGN`；handler 运行中再次 fault 或 SIGSEGV 被屏蔽时
直接按默认动作终止，避免故障指令反复重入。S-mode 页错误仍走 `panic_code`。

F003.7 的无读端 pipe 用独立 `/pipetest` 验收；另起一轮启动，因为 `exec`
会替换 shell：

```text
fortuna> exec /pipetest
pipetest: ignore EPIPE
pipetest: default
```

父进程把 `SIGPIPE` 设为 `SIG_IGN`，再屏蔽 SIGPIPE 后关闭读端并写，得到
`EPIPE(-32)` 且 blocked pending 也立即为 0；解除屏蔽后仍为 0。子进程把
`SIGPIPE` 恢复 `SIG_DFL` 后写，父进程 `wait` 得到 `0x8000000d`（`sig 13`）。

F003.8 的 `SIGSUSPEND` 用独立 `/suspendtest` 验收；另起一轮启动：

```text
fortuna> exec /suspendtest
suspendtest: PASS
```

父进程 `fork` 后睡 20 tick，再给子进程发 SIGTERM/SIGINT；子进程把 SIGTERM
设为 `SIG_IGN`、屏蔽 SIGTERM 后 `user_sigsuspend(0)`。SIGTERM 不进入 pending、
不结束等待；SIGINT handler 运行后返回 -1，子进程确认 pending 0、`last SIGINT`
和旧掩码恢复，父进程 `wait` 到 0 才打印 PASS。

F003.10 的 `SIGWAIT` 用独立 `/sigwaittest` 验收；另起一轮启动：

```text
fortuna> exec /sigwaittest
sigwaittest: wait PASS
sigwaittest: take PASS
sigwaittest: mask PASS
sigwaittest: PASS
```

父进程睡 20 tick 后发 SIGINT；子进程先拒绝空集合、未屏蔽集合和空/坏输出
指针，再在 `sigwait` 中阻塞等待并取走父进程的信号。第二段给自己发 SIGINT，
验证已有 pending 的立即取走；最后读回屏蔽字不变。两段都确认 pending 0、
`last SIGINT` 和 handler 未运行。

## 目录

```text
fortuna/
├─ main.c
├─ sched.c / sched.h
├─ trap.c / trap.h
├─ sbi.h
├─ vm.c / vm.h                # 每进程 Sv32 页表、页帧、空间 clone/free/activate
├─ syscall.c / syscall.h
├─ fd.c / fd.h                # 8 槽 fd 表、VFS/TTY/pipe 端点、dup/dup2
├─ pipe.c / pipe.h            # 4 个 64 B 匿名管道和引用计数
├─ tty.c / tty.h
├─ vfs.c / vfs.h
├─ ramfs.c / ramfs.h
├─ fortunafs.c / fortunafs.h
├─ block_cache.c / block_cache.h
├─ net/                         # Ethernet/ARP/IPv4/UDP 与 UDP goal 接入
│  ├─ net.c / net.h
│  └─ README.md
├─ mkffs.c                    # host 端镜像生成器，不链接内核
├─ process.c / process.h      # 16 个进程槽、fd/vm/父子/退出码/pending 信号；已链接内核
├─ test_process.c              # F001/F002.1/F002.2/F003.1/F003.3-F003.6/F003.10-F003.15/F003.21/F003.23 进程/信号单测
├─ test_fd.c                   # P5.0/F002.1/F003.2/F003.7/F003.16/F003.17/F003.18 fd/pipe/EPIPE/append 单测
├─ test_tty.c                  # 行编辑、光标、历史、kill/yank、Ctrl-C/D 单测
├─ test_vfs.c                  # F003.19/F003.20 VFS 注册/注销/重命名/容量单测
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
│  ├─ virtio_net.c / virtio_net.h
│  └─ README.md
└─ user/
   ├─ lib.h                    # syscall 包装，header-only
   ├─ shell.c                  # U-mode shell
   ├─ exec.c                   # 第二个 U-mode 程序
   ├─ sigtest.c                # F003.5/F003.6 信号 handler、屏蔽字和 SIG_IGN 测试程序
   ├─ pipetest.c               # F003.7 SIGPIPE 忽略和默认终止测试程序
   ├─ suspendtest.c            # F003.8 SIGSUSPEND 等待、忽略信号和掩码恢复测试程序
   ├─ sigwaittest.c            # F003.10 SIGWAIT 等待、原子取走和掩码保持测试程序
   ├─ restarttest.c            # F003.12 EINTR 返回 -3 与 SA_RESTART 自动重执行测试程序
   ├─ altstacktest.c           # F003.13 SA_ONSTACK 备用栈与禁用后普通栈回退测试程序
   ├─ stopconttest.c           # F003.14 SIGSTOP/SIGCONT 与 STOPPED 状态下 SIGKILL 测试程序
   ├─ pgrptest.c               # F003.15 进程组、会话隔离与组信号测试程序
   ├─ unlinktest.c             # F003.19 删除、目录项压缩、重建和非法路径测试程序
   ├─ renametest.c             # F003.20 同层重命名、内容保持、目标冲突和持久化测试程序
   ├─ jobctltest.c             # F003.21 控制终端、前台组切换和跨会话拒绝测试程序
   ├─ faulttest.c              # F003.23/F003.24 页错误、SIGSEGV 与 guard 测试程序
   ├─ ttictest.c               # F003.25 TTIN/TTOU 读写拦截与 TSTP 默认停止测试程序
   ├─ user.ld                  # 测试镜像链接到 0x81000004
   └─ README.md
```

汇编用 GNU as / clang 的 `.S`，不是 NASM；工具链是
`clang --target=riscv32-unknown-elf -march=rv32imac -mabi=ilp32`。
用户 shell 先编译成对象，再由 `llvm-objcopy` 把 `.text/.rodata` 改名为
`.user.text/.user.rodata`，链接进内核的 `.user` 段。F003.18 的 shell `.user`
当时为 16,336 B，五页 20 KiB 余 4,144 B；F003.28 当前 shell 输入对象
`llvm-size` 合计 24,245 B，链接器合并去重后 `.user` 为 24,096 B，占
`0x81000000..0x81005e1f`，六页 24 KiB 余 480 B。用户栈在
`0x81007000..0x81007fff`，代码和栈之间的 `0x81006000..0x81006fff` 是未映射
guard；syscall 用户指针范围只接受 `0x81000000..0x81005fff` 和
`0x81007000..0x81007fff`。每个进程槽有独立的代码六页和栈一页，
`fork` 复制七页。`exec.c`/`sigtest.c`/`pipetest.c`/`suspendtest.c`/`sigwaittest.c`/
`restarttest.c`/`altstacktest.c`/`stopconttest.c`/`pgrptest.c`/`unlinktest.c`/
`renametest.c`/`jobctltest.c`/`faulttest.c`/`ttictest.c`
单独链接成 `0x81000004` 的 ELF，`llvm-objcopy -O binary` 得到正文，前面加
4 字节 `FEXE` 头，再用 `xxd -i` 嵌进内核 `.rodata`，分别注册为 `/exec`、
`/sigtest`、`/pipetest`、`/suspendtest`、`/sigwaittest`、`/restarttest`、
`/altstacktest`、`/stopconttest`、`/pgrptest`、`/unlinktest`、`/renametest`、
`/jobctltest`、`/faulttest`、`/ttictest`。
F003.17 的 `sigtest.bin` 为 3,809 B，`pipetest.bin` 为 1,614 B，
`suspendtest.bin` 为 1,684 B，`sigwaittest.bin` 为 2,324 B，
`restarttest.bin` 为 1,128 B，`altstacktest.bin` 为 844 B，
`stopconttest.bin` 为 1,617 B，`pgrptest.bin` 为 3,026 B，
`unlinktest.bin` 为 1,730 B，`renametest.bin` 为 2,371 B，`jobctltest.bin` 为
3,653 B，`faulttest.bin` 为 1,567 B，`ttictest.bin` 为 3,270 B，
`stopconttest.bin` 为 1,793 B；`kernel.elf` 为 192,984 B；`llvm-size` text
107,960 / data 29,044 / bss 909,552 / dec 1,046,556 / hex ff81c。

## 当前边界

- `SYS_EXEC` 只认 `FEXE` + 平铺 RV32 镜像，不是 ELF 加载器；没有参数和环境。
- 成功 exec 会替换 shell；第二个程序退出后没有 shell 重新拉起。
- 常驻用户进程仍只有 PID 1 的 shell；`fork` 子进程打印 PID 后立即退出并被
  `wait` 回收。没有多线程进程和 COW；F003.27 已有 4 槽 shell 作业表和
  `jobs/fg/bg`，F003.28 把 `fork`/管道前台命令统一接入 `WUNTRACED` 回收，
  Ctrl-Z 停止的作业可 `fg` 继续，重复停止复用同一作业槽。仍没有孤儿进程组
  规则、stopped 作业超时清理和 `bg` 后独立重定向恢复。父进程先于子进程
  退出时，直接子进程 reparent 到 PID 1；PID 1 自己退出时父指针清 0。
- F003.3 只有 pending 位图和默认动作（SIGCHLD 除外）：没有用户 handler 时
  所有信号都终止进程。F003.5 增加最小用户 handler、`sigaction/sigreturn`；
  F003.6 增加每进程 `sig_blocked`、`SIG_IGN` 和 `SYS_SIGPROCMASK`；F003.7
  增加无读端 pipe 的 `SIGPIPE`；F003.8 增加 `SYS_SIGSUSPEND` 的原子等信号
  和旧掩码恢复；F003.9 增加 `SYS_SIGPENDING` 的 blocked pending 查询；
  F003.10 增加 `SYS_SIGWAIT` 的等待和原子取走；F003.11 让 `SIG_IGN` 在发送
  时丢弃 pending，并清理改成忽略前的同号 pending；F003.12 增加 per-signal
  flags、`SYS_SIGACTION_FLAGS` 和 `SA_RESTART`，可打断的阻塞点返回 `-3`；
  F003.13 增加 `SYS_SIGALTSTACK` 和 `SA_ONSTACK`，handler 可用备用栈；
  F003.14 增加 `SIGSTOP/SIGCONT` 和 STOPPED，停住的目标可被 SIGCONT 恢复，
  SIGKILL 会先解冻再终止。F003.15 增加 `pgid/sid`、`getpgid/setpgid/getsid/
  setsid` 和组信号；单进程 `kill` 仍只允许自己或直接子进程，组信号放宽到
  同会话。F003.21 增加控制终端会话和同会话前台组查询/设置；F003.25 增加
  `SIGTTIN/SIGTTOU/SIGTSTP` 默认停止和后台 TTY 读写拦截；F003.27 增加
  `tcsetpgrp` 后台 `SIGTTOU` 检查、wait 停止/继续事件和 shell 4 槽
  `jobs/fg/bg` 作业表。行规程已支持 Ctrl-Z 投递；仍没有孤儿组规则和
  stopped 作业超时清理。
  `kill` 的组形式不实现 POSIX “-1 所有进程”。管道写端关闭后写会收到
  `SIGPIPE`，默认终止；忽略或屏蔽 SIGPIPE 时返回 `EPIPE(-32)`。
  `SIGSUSPEND` 和 `SIGWAIT` 都用 1 tick 轮询，不是信号等待队列。
- F003.21 的控制终端状态只有 `console_session/console_fg_pgrp` 两个全局值：
  PID 1 的会话在启动时认领 console，`tcgetpgrp` 要求 fd 当前是 TTY，
  `tcsetpgrp` 要求调用者属于控制会话、目标组也属于同一会话且仍有活成员。
  `setsid` 后 `sid` 不再等于控制会话，查询/设置都返回 -1。F003.28 增加
  `TIOCSCTTY`（只允许会话组长认领）和 `TIOCEXCL/TIOCNXCL`；console 认领
  不随 shell 退出释放，也没有 tty open/close 路径来重新认领或强制独占。
- TTY 已按 Linux asm-generic 的 `termios/ioctl` 工作，但仍有边界：
  `SYS_READ` 用 10 ms 轮询而不是等待队列；`TIOCOUTQ` 固定返回 0（UART
  同步写）；`OFILL/OFDEL` 只保存标志；`XCASE` 只做单字符大小写映射；
  `TIOCEXCL` 没有 open 路径可强制执行；串口没有窗口尺寸来源，winsize 只能
  由用户程序 `TIOCSWINSZ` 设置。shell 层 Tab 仍是响铃，没有补全和 Ctrl-R
  反向搜索；历史固定 32 条、行缓冲固定 512 B。
- `SYS_READ`、`SYS_FD_READ/WRITE`、`SYS_WAIT` 和 `SYS_SLEEP` 可被可投递信号
  以 `-3` 打断；已经 `PIPE_WOULD_BLOCK` 的 pipe 操作会检查信号，普通文件
  与已有数据不因 pending 信号被误 interrupt。`SA_RESTART` 只重启原始
  `ecall`，不恢复已写入的局部状态；没有 `ERESTARTSYS` 内部返回。
- 备用信号栈没有独立页：它必须落在当前唯一可写的用户栈页
  `0x81007000..0x81008000` 内，至少 256 B、16 B 对齐；handler 运行期间不能
  修改，`SA_ONSTACK` 且未配置时回退普通栈。用户信号帧仍固定 148 B。
- STOPPED 不保存被冻结前的 READY/BLOCKED 原因；SIGCONT 后线程按 READY
  重新竞争，原阻塞系统调用由内核栈里的循环自行重判。SIGSTOP 不进入
  pending，不能注册 handler；SIGCONT 可以注册 handler，DFL/IGN 时忽略。
- 管道只有 4 个、每个 64 B，端点上限受 8 槽 fd 表限制；`|` 只支持一段，
  右侧固定为 `sink`，没有任务并发执行、没有 `pipe2`。`wait` 没有 timeout
  和非阻塞模式；有可投递信号时返回 `-3`，重查只用于兜底丢唤醒。
- `SYS_READ` 通过 TTY 每 10 ms 轮询实现阻塞，不是真正的等待队列；pipe 读写
  也用同样的 10 ms 轮询，不是 pipe 专用等待队列。
- 重定向支持 `cmd > path`、`cmd < path` 和 `cmd >> path`：输出目标必须是已有
  可写文件，`>` 不 truncate，`>>` 从 EOF 追加；输入目标必须是已有可读文件；
  没有引号、转义和重定向组合。
- VFS 是平铺路径表，不是树；`/disk` 是前缀挂载，也没有目录对象和嵌套目录。
- FortunaFS 支持创建空文件、追加/扩展、截断、删除和同层重命名普通文件：
  16 个固定 inode、单块根目录（最多 16 项）、4 个直接块指针，单文件最大
  2 KiB；没有间接块、块位图、权限和 fsck。不能创建嵌套目录，重命名不能跨
  目录或覆盖目标；块分配靠扫描所有 inode 的直接块引用。创建/追加/删除/
  重命名的元数据写入不是事务，失败可能留下孤儿 inode、不可见目录项或已写但
  未计入 size 的数据；`truncate` 不清零被释放块。删除只压缩目录项并清零
  inode，不回收根目录 inode，也不检查打开 fd；旧 fd 在删除后读写返回 -1。
  重命名只改目录项名称，inode/数据/root size 不变，旧 fd 仍指向同一节点。
  VFS 有 23 个节点，创建会在写盘前检查空槽。
- 块缓存 8 槽、写穿、无预读、无回写、无淘汰脏块处理；缓存只按扇区号索引，
  单核且没有并发写者，未实现一致性协议。
- `cat` 通过 fd 每次读 128 字节，由内核 fd offset 推进；没有页缓存，也没有
  `O_CREAT/O_TRUNC`。
- 文件内容在 `.rodata`（ramfs）或 virtio-blk 扇区（FortunaFS）；ramfs 仍然
  只读，覆盖写只对 `/disk` 生效。
- 块设备用轮询等待 used ring，没有中断、DMA 描述符链扩展和批量请求；
  virtio-blk 每次只发一个 512 B 读或写。
- 每线程内核栈固定 4 KiB，线程槽 8 个；用户地址空间六页代码、一页未映射
  guard 和一页栈，没有按需分页、COW 和用户堆增长。U-mode 的页错误已经投递
  `SIGSEGV`，但不会补页或做 COW；S-mode 页错误仍然 panic。F003.28 把代码从
  五页扩到六页，16 个进程槽的代码 BSS 增加 16 KiB。
- `exec` 仍只接受不超过 4 KiB 的 `FEXE` 平铺正文，在本进程页表里临时把第一页
  代码改成 RW，再改回 RX；没有 argv/envp 和 ELF 解析。
- 没有优先级继承和硬实时最坏延迟统计。

## 下一步

F003.12 已补齐 `EINTR` 与 `SA_RESTART`，F003.13 已补齐备用信号栈，
F003.14 已补齐 `SIGSTOP/SIGCONT`，F003.15 已补齐进程组/会话和组信号，
F003.16 已补齐 `<` 输入重定向，F003.17 已补齐无读端写的 `EPIPE(-32)`，
F003.18 已补齐 `>>` 追加重定向，F003.19 已补齐普通文件删除，F003.20 已补齐
同层重命名，F003.21 已补齐控制终端会话和前台组查询/设置，F003.23 已补齐
U-mode 页错误的 `SIGSEGV` 投递，F003.24 已补上代码和栈之间的 guard 页，
F003.25 已补齐后台 TTY 读写拦截和 `SIGTTIN/SIGTTOU/SIGTSTP` 默认停止；
F003.26 已补五页代码布局；F003.27 已补 wait 停止/继续事件、`tcsetpgrp`
后台检查和 shell `jobs/fg/bg`；F003.28 已把 TTY 补成 termios/ioctl 驱动，
含 canonical/raw、UTF-8 编辑、窗口尺寸/横向滚动、BREAK、`SIGQUIT/SIGWINCH`
和 shell 前台 `WUNTRACED` 回收，并把用户代码扩到六页。shell 层的命令/路径
补全、Ctrl-R 反向搜索和多段管道仍可继续扩展；TTY 读仍是 10 ms 轮询，后续
可换成等待队列。页错误方向是 COW 和按需分页。shell `.user` 为 24,096 B，
六页 24 KiB 余 480 B，继续扩 shell 前仍要注意体积。
FortunaFS 的块位图、fsck 和根目录 inode 回收可以独立推进。
