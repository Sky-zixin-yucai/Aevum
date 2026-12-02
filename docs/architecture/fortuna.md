# Fortuna 架构

Fortuna 是目标 RISC-V 的新内核，代码在 `src/kernel/fortuna/`。它从零实现，
旧 x86 内核在 `src/kernel/host/console/robot/`，只作为行为和测试对照。

当前 P2.2.2 + P4.4 + P5.0 + F002.1 + F002.2 + F003.1 + F003.2 + F003.3 + F003.4 + F003.5 + F003.6 + F003.7 + F003.8 + F003.9 + F003.10 + F003.11 + F003.12 + F003.13 + F003.14 + F003.15 + F003.16 + F003.17 + F003.18 + F003.19 + F003.20 是 S-mode 内核 + U-mode shell + ramfs + FortunaFS，
并已接通 virtio-blk 单扇区读写、8 槽写穿缓存、既有文件覆盖写，空文件创建/
追加/扩展/截断，按进程 fd 表上的 `open/read/write/close`，每进程 Sv32
页表、`fork`/`wait`、子进程回收和每线程内核 trap 栈，匿名 pipe、`dup2`、
一段管道和 stdout/stdin/append 重定向，每进程 pending 信号和默认终止，孤儿 reparent，
最小用户信号 handler，每进程信号屏蔽字、`SIG_IGN`、无读端 pipe 的
`SIGPIPE`、原子屏蔽字替换的 `SIGSUSPEND`/`SIGPENDING`、原子取走 blocked
pending 的 `SIGWAIT`，`SIG_IGN` 的生成期丢弃，`EINTR`/`SA_RESTART` 的
可重启阻塞点，`SA_ONSTACK` 备用信号栈，F003.14 的 `SIGSTOP/SIGCONT`
冻结与恢复，F003.15 的进程组/会话和组信号，F003.16 的 stdin 文件重定向，
以及 F003.17 的无读端 `EPIPE(-32)`，F003.18 的 `>>` 追加重定向和
`FD_APPEND`，F003.19 的 FortunaFS 普通文件删除和 `SYS_VFS_REMOVE`，
F003.20 的同层普通文件重命名和 `SYS_VFS_RENAME`，F003.21 的控制终端会话与
`SYS_TCGETPGRP/SYS_TCSETPGRP`，F003.25 的后台 TTY 读写拦截和
`SIGTSTP/SIGTTIN/SIGTTOU` 默认停止：

```text
src/kernel/fortuna/
├─ main.c            # 建立 idle 内核线程、shell 进程 PID 1 和 U-mode 线程
├─ sched.c / sched.h  # 8 个静态线程、32 级优先级、内核栈、fork/wait 唤醒
├─ trap.c / trap.h    # trap 分派、SBI 定时器、PLIC、U-mode ecall
├─ sbi.h              # SBI time 调用、rdtime
├─ vm.c / vm.h        # 16 份 Sv32 进程页表、页帧 clone/free/activate
├─ syscall.c / .h      # 内核 syscall 表，含 SYS_EXEC/VFS(含 REMOVE/RENAME)/fd/PID/FORK/WAIT/PIPE/DUP2/KILL/SLEEP/SIGPROCMASK/SIGSUSPEND/SIGPENDING/SIGWAIT/GETPGID..SETSID/TCGETPGRP/TCSETPGRP
├─ fd.c / fd.h        # 8 槽 fd 表对象，每个进程一份，fork 克隆，pipe 端点
├─ pipe.c / pipe.h    # 4 个 64 B 匿名管道和读写端引用计数
├─ tty.c / tty.h      # 编辑行、回显、退格、Ctrl-C、4 行输入队列、控制终端会话/前台组、前后台读写检查
├─ vfs.c / vfs.h      # 23 个静态节点，ramfs/磁盘文件统一读写
├─ ramfs.c / ramfs.h  # .rodata 文件注册，含 /exec、/sigtest、/pipetest、/suspendtest、/sigwaittest、/restarttest、/altstacktest、/stopconttest、/pgrptest、/unlinktest、/renametest、/jobctltest、/faulttest、/ttictest
├─ fortunafs.c / .h    # FFS1：superblock/inode/根目录/直接块，覆盖/创建/追加/截断/删除/重命名
├─ block_cache.c / .h  # 8 槽、512B、写穿块缓存
├─ mkffs.c            # host 端 1 MiB 镜像生成器，不链接内核
├─ process.c / .h      # 16 个进程槽、每进程 fd/vm/父子/退出码/pending；已链接
├─ test_fd.c          # P5.0/F002.1/F003.2/F003.7/F003.17/F003.18 fd/pipe/EPIPE/append host 单测
├─ test_vfs.c         # F003.19/F003.20 VFS 注册/注销/重命名/容量 host 单测
├─ test_process.c     # F001/F002.1/F002.2/F003.1/F003.3-F003.6/F003.10-F003.15/F003.21 进程/信号 host 单测
├─ arch/riscv/
│  ├─ start.S         # 设置栈、清 BSS、跳 main
│  ├─ trap.S          # 保存 x1..x31/sepc/sstatus，支持换栈
│  ├─ linker.ld       # 内核 0x80200000，用户代码 0x81000000，guard 0x81005000，栈 0x81006000
│  └─ README.md
├─ drivers/
│  ├─ uart.c / .h      # 16550 输出；RX 交给 tty
│  ├─ plic.c / .h      # PLIC context 1，UART0 IRQ 10
│  ├─ virtio_blk.c / .h # virtio MMIO 块设备，512B 扇区读/写
│  └─ README.md
└─ user/
   ├─ lib.h            # header-only syscall 包装
   ├─ shell.c          # U-mode shell，链接 0x81000000
   ├─ exec.c           # 第二个 U-mode 程序，链接 0x81000004
   ├─ sigtest.c        # F003.5/F003.6 信号 handler、屏蔽字和 SIG_IGN 测试，链接 0x81000004
   ├─ pipetest.c       # F003.7 SIGPIPE 忽略和默认终止测试，链接 0x81000004
   ├─ suspendtest.c    # F003.8 sigsuspend 等待、忽略信号和掩码恢复测试，链接 0x81000004
   ├─ sigwaittest.c    # F003.10 sigwait 阻塞等待、原子取走和掩码保持测试，链接 0x81000004
   ├─ restarttest.c    # F003.12 EINTR 返回 -3 与 SA_RESTART 自动重执行测试，链接 0x81000004
   ├─ altstacktest.c   # F003.13 SA_ONSTACK 备用栈与普通栈回退测试，链接 0x81000004
   ├─ stopconttest.c   # F003.14 SIGSTOP/SIGCONT、PSTATE 与冻结后 SIGKILL 测试，链接 0x81000004
   ├─ pgrptest.c       # F003.15 进程组/会话和组信号测试，链接 0x81000004
   ├─ jobctltest.c     # F003.21 控制终端与前台组测试，链接 0x81000004
   ├─ faulttest.c      # F003.23/F003.24 页错误、SIGSEGV 与 guard page 测试，链接 0x81000004
   ├─ ttictest.c       # F003.25 后台读写拦截和 TSTP 停止测试，链接 0x81000004
   ├─ user.ld          # 用户测试镜像链接脚本
   └─ README.md
```

## 启动路径

1. OpenSBI 在 M-mode 初始化，跳到 `0x80200000` 的 S-mode `_start`。
2. `_start` 设置 `sp=stack_top`，清 BSS，`call main`。
3. `main` 初始化进程表、线程表、Sv32 页表、`stvec`、PLIC、TTY、ramfs、UART RX；
   在启用页表前初始化 virtio MMIO 和块缓存，校验 FortunaFS superblock 并把
   根目录注册为 `/disk`。
4. 建立 idle 和 `0x81000000` 的 U-mode shell（优先级 7），启用 `satp`。
5. 主线程 `thread_exit()`，调度器进入 U-mode shell。
6. 用户 shell 打印 `Fortuna user shell (U-mode)` 和 `fortuna> `，
   用 `SYS_READ` 阻塞读行；没有输入时线程 BLOCKED，idle 运行。

## Sv32

- 内核根表 `kernel_pt[1024]` 映射 PLIC `0x0c000000`、UART `0x10000000`、
  `0x80000000` 4 MiB 内核大页和 `0x81000000` 引导镜像大页。
- 每个进程槽有独立 `space_roots[16][1024]`、`space_l1[16][1024]`、五页代码
  `space_code[16][0x5000]` 和一页栈 `space_stack[16][4096]`，全部 4 KiB 对齐。
- 进程二级表第 0..4 项：五页代码 `0x81000000..0x81004fff` 为 U|RX；第 5 项
  `0x81005000` 保持 0 作为 guard；第 6 项栈页 `0x81006000..0x81006fff` 为
  U|RW；不同进程同一 VA 指向不同物理页。
- `satp` 使用 Sv32，ASID 0；`vm_space_activate()` 切换进程根表，无当前进程时
  回内核根表并 `sfence.vma`。
- `SYS_FORK` 用 `vm_space_clone()` 深拷贝六页；`SYS_WAIT` 回收后
  `vm_space_free()` 只清 `used`，页帧留给同槽下次分配。
- `SYS_EXEC` 通过 `vm_space_code_writable()` 把当前进程第一页代码临时改成
  U|RW，复制完再用 `vm_space_code_executable()` 改回 U|RX，并执行
  `sfence.vma` + `fence.i`。
- 当前没有按需分页、COW 和用户堆；U-mode 页错误已由 F003.23 转成
  `SIGSEGV`，F003.24 增加栈 guard，S-mode 页错误仍直接 panic。

## trap 与调度

`trap.S` 在栈上保存 `x1..x31 / sepc / sstatus`，一帧 144 字节。
`trap_handler()` 处理定时器/软件中断/外部中断和 U-mode `ecall`。
需要切换时，当前线程保存 frame 指针，`sret` 恢复目标线程的 frame 和栈。

软件中断用 `sip.SSIP` 触发主动 yield/sleep/exit；S-mode `ecall` 留给 SBI。

F003.1 起每个线程有独立 4 KiB 内核栈（`stacks[8][4096]`）。U-mode 陷入时
`sscratch` 保存内核栈顶，`trap_entry` 换栈后才分配 frame；S-mode 嵌套陷入继续
用当前内核 sp。帧里的 `regs[1]` 是陷入前实际 sp，`pad[1]` 是该线程内核栈顶，
U-mode 返回前写回 `sscratch`。`thread_create_user/thread_fork_user` 都把 frame
放在内核栈顶，不再借用用户栈。这样 `sched_switch()` 切换 `satp` 时，内核 C 栈
和 trap frame 始终在 `0x80000000` 内核大页里。阻塞 syscall 仍在
`wait_interrupt()` 中重新打开 `sstatus.SIE`。

## 终端与 syscall

- UART RX 中断读空 FIFO，每个字符交给 `tty_input()`。
- `tty_input()` 维护编辑行：可打印字符回显，退格发 `\b \b`，
  Ctrl-C 丢弃编辑行并置中断标志。
- 回车把编辑行拷进 4 行环形队列；队列满时响铃并丢弃这一行。
- `tty_read_line()` 由 `SYS_READ` 调用，队列空时 `thread_sleep(1)`，每 10 ms 轮询。
- `SYS_READ/SYS_WRITE/SYS_EXIT`、VFS 枚举/读取/覆盖写/创建/追加/截断、fd
  打开/读写/定位/关闭、块缓存计数、tick、线程槽查询、`SYS_GETPID`、
  `SYS_THREAD_PID`、`SYS_PROC_STATE`、`SYS_PROC_BLOCKS`、`SYS_FORK`、
  `SYS_WAIT`、`SYS_PIPE`、`SYS_DUP`、`SYS_DUP2`、`SYS_PIPE_COUNT`、
  `SYS_KILL`、`SYS_SIG_PENDING`、`SYS_SIG_LAST`、`SYS_SLEEP`、`SYS_PROC_PPID`、
  `SYS_SIGACTION`、`SYS_SIGRETURN`、`SYS_SIGPROCMASK`、`SYS_SIGPENDING`、
  `SYS_SIGWAIT` 和 `SYS_EXEC`。
- 每个进程有 8 槽 fd 表；`fd_table_init()` 预置 TTY stdin/stdout/stderr，
  `SYS_OPEN` 把 VFS 节点绑到最小空槽，`SYS_FD_READ/WRITE` 用每个 fd 自己的
  offset 推进，`SYS_FD_SEEK` 只允许文件大小内，`SYS_CLOSE` 释放槽。syscall
  从 `process_current()->fds` 取表；没有当前进程时返回 -1。
- `pipe.c` 维护 4 个 64 B 环形 pipe。`SYS_PIPE` 分配读/写端点，
  `SYS_DUP2` 把端点接到 fd0/fd1；pipe 端点按读者/写者计数，fork 克隆 fd 表时
  递增、close/exit 时递减。空且有写端、满且有读端时 syscall 层每 10 ms
  睡眠重试；写端全关读到 0，读端全关写投递 SIGPIPE，继续执行时返回 `EPIPE(-32)`。
- shell 的 `|` 只支持一段，右侧固定 `sink`；子进程执行左侧命令并写 pipe，
  父进程读 pipe 到 EOF 后 wait。`>` 保存 stdout、打开已有可写文件并 `dup2`
  到 fd1，命令后恢复；不 truncate。`>>` 用 `FD_WRONLY|FD_APPEND` 打开，
  `dup2` 后 fd1 保留 append；`<` 保存 stdin、打开已有可读文件并
  `dup2` 到 fd0，命令后恢复终端。
- `process.c` 有 16 个静态进程槽，每个进程持有 fd 表、绑定线程、父子指针和
  一份 vm space。shell 启动时分配 PID 1、置 READY、绑定 U-mode 线程；
  `sched_switch()` 切换时同步 current process 和 `satp`，切到 idle 清空。
  `ps` 显示 `PID TID PRI TSTATE PSTATE BLK`。
- F002.2 在 `set_thread_state()` 里统一写线程状态，并把 READY/RUNNING/
  BLOCKED/ZOMBIE/STOPPED 映射到进程状态；进入 BLOCKED 时递增 `process->blocks`。
  `ps` 的 BLK 列来自 `SYS_PROC_BLOCKS`，统计 TTY 每 10 ms 轮询产生的 sleep。
- F003.1 的 `SYS_FORK` 克隆 vm 五页和 fd 表，建立子进程和子线程；父返回子 PID，
  子返回 0。`SYS_WAIT` 阻塞等待 ZOMBIE 子进程，释放线程槽、vm 和 PCB 后返回
  子 PID 和退出码。`SYS_EXIT` 保存退出码并在父进程等待时唤醒它。
- F003.3 的 `struct process` 增加 `pending/last_sig`。`SYS_KILL`
  只允许自己或直接子进程，目标 BLOCKED 时唤醒。`trap_handler` 在返回 U-mode
  前取 pending：SIGCHLD 丢弃，其余按默认动作终止，`exit_code=0x80000000|sig`，
  关闭 fd 表并给父进程置 SIGCHLD。`SYS_SLEEP` 走 `thread_sleep()`，进入睡眠
  前先检查会终止的 pending，避免信号与 sleep 之间丢唤醒。
- F003.4 在 `SYS_EXIT` 和信号默认终止路径调用
  `process_reparent_orphans()`：直接子进程移到 PID 1；PID 1 自己退出或不可用
  时父指针清 0。`SYS_PROC_PPID=36` 的 `a0` 是线程槽，经
  `sched_thread_pid()` + `process_find()` + `process_parent_pid()` 返回父 PID。
  `SYS_WAIT` 改为 1 tick 重查，兜住 `waiting_child` 已置位但线程尚未 BLOCKED
  时子进程退出的窄窗口。
- F003.5 的 `struct process` 增加 `sig_handler[32]` 和 `in_handler`。
  `SYS_SIGACTION(37)` 允许注册 1..31 中除 SIGKILL(9)、SIGSTOP(19) 之外的
  handler；handler 必须在用户代码页且 2 B 对齐。`trap_handler` 返回 U-mode
  前若有 handler，就在用户栈上构造 `signal_frame`（F003.12 起 148 B），令 `a0=sig`、
  `a1=帧`、`sepc=handler`，强制 `sstatus=SPIE|SUM`；`SYS_SIGRETURN(38)`
  校验帧 magic/范围/sepc/sp 后恢复原上下文。`in_handler` 内除 SIGKILL 外
  延迟投递；SIGKILL 优先默认终止。`fork` 继承 handler 表，`exec` 清空；
  `/sigtest` 覆盖 SIGINT 延迟投递和 SIGCHLD handler。
- F003.6 的 `struct process` 增加 `sig_blocked`；`SYS_SIGPROCMASK(39)` 用
  `a0=how`（BLOCK/UNBLOCK/SETMASK）、`a1=mask`、`a2=oldp` 修改屏蔽字，
  `oldp` 可空或指向用户栈 4 B。`SIGKILL/SIGSTOP` 位被强制清掉；
  `SIG_IGN` 在投递时清 pending 并继续；F003.11 把该丢弃前移到信号生成时。
  `trap_handler` 用
  `process_signal_peek_unblocked()` 跳过 blocked 位；`fork` 复制屏蔽字，
  `exec` 保留；`sys_sleep` 排除 blocked 位，并在 SIGCHLD 为 DFL/IGN 时不
  让 SIGCHLD 打断睡眠。`/sigtest` 增加 SIGTERM 忽略和 SIGINT block/unblock。
- F003.7：`pipe_write` 在 `readers==0` 时返回 `PIPE_NO_READER`；
  F003.17 把该值定为公开 `EPIPE(-32)`，`sys_fd_write` 看到后给当前进程置
  `SIGPIPE(13)` 并把 -32 返回用户。默认
  动作走既有终止路径，退出码 `0x8000000d`；`SIG_IGN` 清 pending（F003.11 后
  不再进入 pending）；被屏蔽时
  留 pending；有 handler 时在返回 U-mode 进入。`/pipetest` 分成父进程
  `SIG_IGN` 和 `fork` 子进程 `SIG_DFL` 两段，避开 `/sigtest` 的 4092 B 上限。
- F003.8 的 `SYS_SIGSUSPEND(40)` 用 `a0=mask`：保存旧屏蔽字，按
  `SIG_SETMASK` 规则替换（清掉 `SIGKILL/SIGSTOP` 位），每 tick 检查
  `pending & ~sig_blocked`；`SIG_IGN` 和默认忽略的 SIGCHLD 先清 pending，
  其余可投递信号结束等待。F003.11 后 ignored 信号不再进入 pending。返回前恢复旧屏蔽字并置 `a0=-1`，信号由返回
  U-mode 的统一路径投递；`/suspendtest` 用父进程给子进程发 SIGTERM/SIGINT，
  验证忽略信号不打断、SIGINT handler 运行和旧屏蔽字恢复。
- F003.9 的 `SYS_SIGPENDING(41)` 用 `a0=set`，只读查询当前进程的
  `pending & sig_blocked` 并写入用户栈 `u32`；空指针、越界指针或无效进程
  返回 -1。它本身不消费、不清理；`SIG_IGN` 已在 F003.11 的信号生成时丢弃。
  真实等待仍走 `SIGSUSPEND`。`/sigtest` 在 SIGINT 屏蔽阶段增加 `pending PASS`。
- F003.10 的 `SYS_SIGWAIT(42)` 用 `a0=set`、`a1=u32 *sig`。`set` 必须非空且
  全部落在 `sig_blocked` 内；内核每 tick 检查 `pending & set`，用
  `process_signal_take()` 取走最低信号位，更新 `last_sig` 并把信号号写回
  用户栈，返回 0。取走与检查之间不切进程，因此是原子快照；屏蔽字不变，
  handler 不运行。空集合、未屏蔽集合、空/越界输出指针返回 -1；等待期间
  其他可投递信号先返回 -1，交给返回 U-mode 的统一投递。`/sigwaittest`
  覆盖阻塞等待、已有 pending 的立即取走和掩码保持。
- F003.11 在 `process_signal_send()` 中先看目标 handler：若为 `SIG_IGN`，
  清掉同号 pending、记录 `last_sig` 后成功返回，不再置 pending；`sigaction`
  把某信号改成 `SIG_IGN` 时也清掉已有 pending。这样 `SIGPENDING` 不会看到、
  `SIGWAIT` 也不会取走被忽略的 blocked 信号。`/pipetest` 的忽略段先屏蔽
  `SIGPIPE` 再触发无读端写，验证旧模型会留下的 blocked ignored pending 为 0。
- F003.12 的 `struct process` 增加 `sig_flags[32]`、`active_sig` 和
  `restart_pc/restart_a0`。`SYS_SIGACTION_FLAGS(43)` 在原有 handler ABI 上
  增加 `SA_RESTART=1`，`SIG_DFL/SIG_IGN` 时 flags 清 0。`trap_handler` 在
  `ecall` 前把原始 `a0` 写入 `frame->pad[0]`；`SYS_FD_READ/WRITE` 只有先得到
  `PIPE_WOULD_BLOCK` 才进入检查信号的阻塞循环，`SYS_WAIT` 在重查前、
  `SYS_SLEEP` 在进入和醒来后、`tty_read_line` 在输入队列为空时，检测到
  `process_signal_interrupt_pending()` 返回 `-3`。`deliver_handler` 把重入点
  和原始 `a0` 放进 148 B 信号帧；`SYS_SIGRETURN` 若该信号带 `SA_RESTART`，
  把 `sepc` 指回 `ecall` 并恢复 `a0`，否则保留 `-3`。`/restarttest` 用
  SIGCHLD 打断 pipe read 验证两条路径。
- F003.13 的 `struct process` 增加 `sig_alt_base/size/valid/active`。
  `SYS_SIGALTSTACK(44)` 用 `a0=base`、`a1=size`、`a2=oldp` 设置备用栈：
  `base=size=0` 关闭；非空区间必须 16 B 对齐、至少 256 B，且完全落在
  `0x81006000..0x81007000` 用户栈页内；handler 运行期间拒绝修改。
  `SYS_SIGACTION_FLAGS(43)` 增加 `SA_ONSTACK=2`；`deliver_handler` 在该信号
  带 `SA_ONSTACK` 且备用栈有效时，把 148 B 信号帧放到 `base+size` 顶部，
  handler 的 `sp` 从帧下方开始，否则继续用原用户栈。`SYS_SIGRETURN` 恢复
  原 `sp` 即回到原栈。`fork` 复制区间但子进程 `active=0`，`exec` 清空。
  `/altstacktest` 用信号帧地址判断备用栈/普通栈两条路径。
- F003.14 在 `sched.c` 增加 `sched_stop_process/sched_continue_process`：前者把
  绑定线程从 READY/RUNNING/BLOCKED 置 `THREAD_STOPPED`，经 `set_thread_state`
  同步 `PROCESS_STOPPED`，清掉 pending SIGSTOP 后 `sched_request()` 触发切换；
  后者只把 STOPPED 放回 READY，恢复是重新竞争而不是直达 RUNNING。
  `SYS_KILL` 接受 SIGSTOP(19)/SIGCONT(18)：19 直接冻结并返回 -1 仅当冻结失败，
  18 解冻后投递 pending，9 先解冻再投递，否则停住的进程收不到致命信号。
  `deliver_signals` 对 SIGSTOP 兜底冻结；SIGCONT 有 handler 时投递，DFL/IGN
  忽略。`process_signal_interrupt_pending` 不把默认 SIGCONT 算作打断。
  `/stopconttest` 覆盖冻结、`ps` 的 PSTATE=6、恢复、再次冻结后 SIGKILL。
- F003.15 给 `struct process` 增加 `pgid/sid`，分配时都置为自身 PID；
  `SYS_FORK` 把子进程改成父进程的组和会话，`exec` 保留。`SYS_GETPGID(45)`/
  `SYS_GETSID(47)` 的 `a0=0` 表示自己，非零只允许自己或直接子进程；
  `SYS_SETPGID(46)` 的 `a1=0` 表示目标 PID，拒绝会话组长、跨会话组和不存在
  的组；`SYS_SETSID(48)` 拒绝已是组长的进程，成功后 `sid=pgid=pid`。
  `sys_kill` 先按符号解析目标：正数走原有单进程权限，0 取当前组，负数取
  组 `-pid`；组内逐槽匹配 `pgid`、要求 `sid` 相同、跳过 ZOMBIE，至少投递
  一个才成功。`kill_deliver` 抽出单目标 STOP/CONT/KILL 语义，组循环复用。
  `/pgrptest` 覆盖继承、自建组、加入组、setsid、跨会话拒绝和组 STOP/
  CONT/KILL。
- F003.18 给 `struct fd_entry` 增加 `append`，`FD_APPEND=4` 只允许与
  `FD_WRONLY/FD_RDWR` 组合；`fd_open` 在 append 时把 offset 设到 EOF。
  `fd_write` 的 append 分支走 `vfs_append_node`，普通写仍走
  `vfs_write_node`；`entry_copy` 必须复制 `append`，否则 shell 的
  `user_dup2(fd,1)` 会让 fd1 丢失追加语义。shell parser 把 `>>` 映射为
  `mode=2`，`run_redirect` 用 `FD_WRONLY|FD_APPEND` 打开并恢复 stdout。
  `>>` 不 truncate、不创建文件，无盘只读文件在 `fd_open` 阶段失败。
- F003.19 新增 `SYS_VFS_REMOVE(49)`。`sys_vfs_remove` 把用户路径拷进
  `VFS_NAME_MAX+1` 缓冲，失败或 `fortunafs_remove` 失败时返回 -1。
  `remove_file()` 验证已挂载、可写回调、根目录单块和 32 B 对齐后，按目录项
  32 B 前移压缩，缩短 root size，写回目录块和 root inode；再清零目标 inode
  的 `mode/size/blocks/direct`，最后 `vfs_unregister()`。`vfs_unregister()`
  清空 used/name/data/size/inode/回调和 used 标志，槽可复用。
  VFS 容量从 13 提到 20：F003.19 时 ramfs 13 个文件 + 干净磁盘 4 个文件已占
  17 槽。
  `/unlinktest` 覆盖中间项压缩、删一留一、删除后 reopen 失败、同名重建、
  目录/只读/不存在路径拒绝。
- F003.20 新增 `SYS_VFS_RENAME(50)`。`sys_vfs_rename` 依次拷贝两个用户路径，
  任一失败返回 -1。`rename_file()` 要求已挂载、旧/新路径都是
  `/disk/<name>`、旧节点存在且可写、目标节点不存在；同名直接返回 0。
  它读取根 inode 和目录块，定位旧项并确认目标项不存在，然后调用
  `vfs_rename()` 原地改 VFS 节点名，再清零 24 字节名字段、写入新名字和长度，
  最后 `block_write`。写失败时把 VFS 名称改回旧名；成功时 inode、数据块、
  根目录大小和 inode 表都不变。
  `vfs_rename()` 在原槽改 `name`，不新增/释放槽；旧节点不存在、新名过长或
  被其他节点占用返回 -1，同名返回 0。`/renametest` 覆盖旧名消失、内容与
  追加保留、目标冲突、同名 no-op、二次重命名和重启持久化；F003.20 时 ramfs
  为 14 个文件 + 干净磁盘 4 个文件共 18 槽。
- F003.21 新增控制终端会话和前台进程组。`tty.c` 增加
  `console_session/console_fg_pgrp` 两个全局值：`tty_claim_controlling(sid,
  pgid)` 只允许第一次认领，`main.c` 在 `process_alloc()` 得到 PID 1 后调用；
  `tty_foreground_pgrp(sid)` 只对 console 会话返回前台组，
  `tty_set_foreground(sid, pgid)` 只平移该值。`process_group_in_session(pgid,
  sid)` 扫描非 UNUSED/ZOMBIE 进程，确认目标组在当前会话仍有成员。
  `SYS_TCGETPGRP(51)` 先检查 `a0` 在当前 fd 表里是 `FD_TYPE_TTY`，再按调用者
  `sid` 查前台组；`SYS_TCSETPGRP(52)` 还要求 `pgid` 非 0、在控制会话内存在。
  子会话 `setsid` 后 `sid` 不再匹配，查询/设置返回 -1。`/jobctltest` 覆盖
  初始前台组、非法 fd/pgid、子组建组后切换、子会话失败和跨会话拒绝。
  ramfs 增加 `/jobctltest` 后为 15 个文件，加磁盘 4 个共 19 槽；
  `VFS_MAX_NODES` 从 20 扩到 22。
- F003.25 增加 `SIGTSTP(20)/SIGTTIN(21)/SIGTTOU(22)` 和后台 TTY 读写检查。
  `tty_process_is_foreground()` 对无控制终端/非控制会话放行，同会话要求
  `pgid == console_fg_pgrp`；`tty_check_read/write()` 在后台组时投
  `SIGTTIN/SIGTTOU`，`SIG_IGN` 时放行。`sys_read`、`sys_write`、
  `sys_fd_read`、`sys_fd_write` 拦截后返回 `-3`，返回 U-mode 前由
  `deliver_signals()` 停住；
  三个信号的 `SIG_DFL` 调 `sched_stop_process()`，不再按“其余信号终止”。
  `trap_handler` 的 U-mode ecall 分支先处理待决 `SIGKILL`，避免 STOPPED
  进程恢复后先 `exit`、退出码压过致命信号。`/ttictest` 覆盖 TTIN/TTOU/TSTP；
  ramfs 增加 `/ttictest` 后为 17 个文件，加磁盘 4 个共 21 槽，
  `VFS_MAX_NODES` 仍是 23。
- `SYS_EXEC` 只接受 `FEXE` 头的平铺 RV32 镜像；把正文拷到当前进程
  `0x81000004`，清零通用寄存器（保留 `x2=0x81007000`），设置 `sepc/sstatus`
  后 `sret`。成功后不返回；失败返回 -1。第二个程序退出后只剩 idle，没有
  shell 重启。

## VFS 与两层文件

- `vfs.c` 维护 23 个静态 `vfs_node`，节点名不超过 24 字节，不分配堆。
- 节点有两种后端：ramfs 的 `.rodata` 指针，或 FortunaFS 的 inode + 读写/
  截断回调。
- `vfs_register()` 注册 ramfs 内存节点；`vfs_register_file(name, size, inode,
  read, write, truncate)` 注册磁盘节点；`vfs_has_free_slot()` 供创建前检查容量。
- `vfs_unregister(path)` 精确找到 used 节点后清零名字、数据、size、inode 和
  三类回调，使槽可复用；找不到返回 -1。
- `vfs_rename(old_path, new_path)` 在原槽内改节点名，不新增/释放槽；旧节点
  不存在、新名过长或被其他节点占用返回 -1，同名返回 0。
- `vfs_lookup()` 只做平铺精确匹配；没有目录对象、权限和动态挂载。
- `vfs_read_node(node, offset, buf, len)` 统一按 offset 读取，ramfs 直接复制，
  磁盘节点调用 `fortunafs` 的块读取。
- `vfs_write_node(node, offset, buf, len)` 只允许已有文件大小内覆盖；ramfs
  没有写回调，磁盘节点调用 `fortunafs.write_file()`。
- `vfs_append_node(node, buf, len)` 以 `node->size` 为 offset 调写回调，成功后
  自行递增 `node->size`；`vfs_truncate_node(node, size)` 只允许收缩。
- `ramfs_init()` 注册 `/motd`、`/README`、`/hello.txt`、`/exec`、`/sigtest`、
  `/pipetest`、`/suspendtest`、`/sigwaittest`、`/restarttest`、
  `/altstacktest`、`/stopconttest`、`/pgrptest`、`/unlinktest` 和
  `/renametest`，内容在内核 `.rodata`。
- `fortunafs_mount("disk")` 读 FFS1 superblock、根 inode 和根目录块，把条目
  注册成 `/disk/<name>`；干净镜像初始是 `hello.txt`、`long.txt`、`README`、
  `scratch.txt`，之后可由 `touch` 增加。
- F002.1 的 `fd.c` 按 `struct fd_table` 操作：节点、offset、readable/writable、
  TTY/VFS 类型；`cat` 走 `SYS_OPEN → SYS_FD_READ → SYS_CLOSE`，`write` 走
  `SYS_OPEN → SYS_FD_SEEK → SYS_FD_WRITE → SYS_CLOSE`。旧
  `SYS_VFS_OPEN/READ/WRITE` 仍给 `append/truncate/ls` 使用。
- `/exec`、`/sigtest`、`/pipetest`、`/suspendtest`、`/sigwaittest`、
  `/restarttest`、`/altstacktest`、`/stopconttest`、`/pgrptest`、
  `/unlinktest` 和 `/renametest` 都是 4 字节 `FEXE` 头 + 各 `user/*.c` 的
  平铺正文，由 `xxd -i` 嵌进内核。

FortunaFS v1 的磁盘布局：

- sector 0 superblock：magic `FFS1`、version 1、block size、total blocks、
  inode start/count、root inode、data start。
- sector 1 inode 表：16 个 32 字节 inode，含 mode、size、块数和 4 个直接块指针。
- sector 2 根目录：每项 32 字节（inode + 名字长度 + 24 字节名字），最多 16 项。
- sector 3 起文件数据；单文件最多 2 KiB，没有间接块。

`mkffs.c` 在 host 上生成 1 MiB 镜像；内核端 `fortunafs.c` 解析并支持三种写：
已有字节覆盖、从 EOF 追加/扩展、只收缩的截断。覆盖写按 512 B 块读-改-写，
经 `block_cache` 写穿；追加缺块时扫描所有 inode 的 4 个直接块引用找空闲块，
新块先清零，数据落盘后再 `save_inode()`；创建写空 inode、根目录项和 root
inode size；截断重写 size/blocks/direct，不清零被释放块；删除压缩目录项、
缩短 root size 并清零目标 inode，数据块由后续分配扫描释放；重命名原地改
目录项名称，不改 inode、数据块、root size 或 inode 表。删除不检查打开 fd，
旧 fd 指向已注销节点后读写失败；重命名后旧 fd 仍指向同一个节点。没有嵌套
目录、块位图、权限、fsck 和事务；创建/追加/重命名失败可能留下孤儿 inode、
不可见目录项、已写但未计入 size 的数据，或只回滚了 VFS 名称。挂载是前缀式
的：根目录项展开为 `/disk/<name>`，不是 VFS 目录树。

## 块缓存

- `block_cache.c` 固定 8 槽，每槽 512 B，按 sector 线性查找。
- 读命中直接复制；缺失时 `virtio_blk_read()` 后填槽。
- 写先 `virtio_blk_write()` 写穿，成功后更新/填充槽；失败失效槽。
- round-robin 替换，没有 dirty 位、回写、预读和并发协议。
- `SYS_BLOCK_STAT` 暴露命中/缺失/写穿计数，shell `cache` 打印。

## virtio-blk

- `drivers/virtio_blk.c` 扫描 `0x10001000 + i*0x1000` 的 8 个 MMIO 槽，
  用 magic、version、device id 2 定位块设备。
- legacy 走 `GuestPageSize/QueuePFN`，used ring 对齐到 4 KiB；modern 走
  64 位 desc/avail/used 地址和 `QueueReady`，协商 `VIRTIO_F_VERSION_1`。
- 8 项 split queue，请求链 16 字节头 + 512 字节扇区 + 1 字节状态；
  读用 `T_IN` 且数据描述符可写，写用 `T_OUT` 且数据描述符只读；
  `fence` 后 `QueueNotify`，轮询 used ring，超时 2,000,000 个 `rdtime`。
- 启动时打印 `virtio-blk: base ... v1/v2 sectors ...` 和
  `fortunafs: mounted /disk, files 4`（干净镜像）；`touch` 增加文件后计数变大。
- 没有批量请求、中断完成、分区和 DMA 缓存维护；每次一个 512 B 读或写。

## 中断

- 定时器用 SBI `set_timer`，QEMU `virt` 时基 10 MHz，10 ms 一次。
- PLIC 用 S-mode context 1，UART0 IRQ 10。
- UART RX 只做输入，行编辑在 `tty.c`。

## 还没接

- COW、按需分页和用户堆增长；U-mode 页错误已转 `SIGSEGV`，guard 已加，
  S-mode 页错误仍 panic。
- 嵌套 handler 和完整作业控制；`SIGSTOP/SIGCONT` 已在 F003.14 接通，
  但只冻结一个绑定线程且不保存原阻塞原因。备用信号栈已用
  `SYS_SIGALTSTACK` 接通但只能落在现有用户栈页内。`SIGSUSPEND`/`SIGWAIT`
  仍是轮询等待，不属于可重启系统调用。
- F003.21 已有控制终端会话、前台组查询/设置和 `setsid` 解绑，F003.25 已补
  `SIGTTIN/SIGTTOU/SIGTSTP` 默认停止和 TTY 前后台读写拦截；F003.27 已补
  shell 4 槽 `jobs/fg/bg` 作业表、后台 `tcsetpgrp` 的 `SIGTTOU` 检查，以及
  `wait` 的 STOPPED/CONTINUED 事件。仍缺终端行规程 Ctrl-Z、孤儿组规则、
  stopped 作业超时清理和完整 POSIX 作业控制。F003.15 的 `pgid/sid` 和同会话
  组信号仍在。父进程先退出时直接子进程只 reparent 到 PID 1，没有孤儿组规则；
  单进程 `kill` 仍只允许自己或直接子进程。
- 多段管道、引号/转义、并发命令组和完整作业控制。
- FortunaFS 的嵌套目录、块位图、fsck 和事务回滚。
- 优先级继承、硬实时最坏延迟测量。

Fortuna 不参与 Web 展示和订阅链路。旧 x86 内核仍是另一条独立内核线。
