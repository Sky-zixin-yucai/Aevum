# Fortuna

Fortuna 是 Aevum 的目标 RISC-V 内核，代码在 `src/kernel/fortuna/`。
它从零实现，不复用旧 x86 内核的代码；旧 x86 内核只作为行为对照。

当前是 P2.2.2 + P4.4 + P5.0 + F002.1 + F002.2 + F003.1 + F003.2 + F003.3 + F003.4 + F003.5 + F003.6 + F003.7 + F003.8 + F003.9 + F003.10 + F003.11 + F003.12 + F003.13 + F003.14 + F003.15 + F003.16 + F003.17 + F003.18 + F003.19 + F003.20 + F003.21 + F003.22 + F003.23 + F003.24 + F003.25 + F003.26 + F003.27：

- OpenSBI 以 M-mode 引导，内核在 S-mode、`0x80200000` 运行。
- S-mode trap frame、10 ms 定时器、固定优先级内核线程调度已接通。
- Sv32 页表启用；shell 在 U-mode `0x81000000` 运行，代码五页，guard 在
  `0x81005000`，栈在 `0x81006000`。
- `SYS_READ` 阻塞读终端，`SYS_WRITE` 输出，`SYS_EXIT` 记录退出码并退出。
- `SYS_EXEC` 从 VFS 装入 `FEXE` 平铺镜像，跳到第二个 U-mode 程序。
- 每个进程有 8 槽 fd 表，`0/1/2` 预置 TTY stdin/stdout/stderr；P5.0 增加
  `open/read/write/close/seek`，`cat` 和 `write` 改走 fd。
- F002.1 把 `process.c` 链接进内核：16 个静态进程槽，每个进程持有 fd 表并
  绑定一个线程；shell 是 PID 1，`ps` 显示 `PID TID PRI TSTATE PSTATE BLK`，
  `pid` 打印当前 PID。F002.2 让进程状态跟随线程状态，BLK 记录进入 BLOCKED
  的累计次数。
- F003.1 给每个进程独立 Sv32 根页表和用户页帧：当前五页代码、一页栈，按进程槽
  静态分配。`SYS_FORK` 深拷贝六页和 fd 表，父进程返回子 PID，子进程返回 0；
  `SYS_WAIT` 阻塞等待并回收子进程，返回子 PID 和退出码。每线程有独立 4 KiB
  内核栈，trap frame 经 `sscratch` 从用户栈切到内核栈。
- F003.2 增加 4 个 64 B 匿名 pipe、`SYS_PIPE/SYS_DUP/SYS_DUP2` 和 fd 端点
  引用计数；shell 支持 `cat /README | sink`、`cmd > path` 和 `cmd < path`。`SYS_PIPE_COUNT`
  供 `cache` 观察管道对象是否释放。
- F003.3 给进程增加 pending 位图和 `last_sig`，接通 `SYS_KILL`、
  `SYS_SIG_PENDING`、`SYS_SIG_LAST`、`SYS_SLEEP`。返回 U-mode 前取 pending：
  SIGCHLD 忽略，其余按默认动作终止，退出码高 8 位编码信号号；子进程退出给
  父进程置 SIGCHLD，`SYS_WAIT` 回收时清除。shell 增加 `spawn/kill/wait/sig`。
- F003.4 在父进程正常退出或信号终止时，把直接子进程 reparent 到 PID 1；
  PID 1 自己退出/不可用时父指针清 0。`SYS_PROC_PPID=36` 按线程槽读父 PID，
  shell 增加 `ppid [pid]` 和 `orphan [child-sig]`，覆盖正常退出和 `kill`
  退出两条孤儿收养路径。
- F003.5 增加最小用户信号 handler：`SYS_SIGACTION(37)` 注册 handler，
  `SYS_SIGRETURN(38)` 恢复被信号打断的上下文。帧在用户栈上，handler ABI 为
  `handler(sig, frame)`；`SIGKILL/SIGSTOP` 不允许注册，`SIGKILL` 永远默认终止，
  `in_handler` 内其他信号延迟到 `sigreturn` 后。`fork` 继承 handler 表，`exec`
  清空。独立 `/sigtest` 覆盖 SIGINT 延迟投递和 SIGCHLD handler。
- F003.6 增加每进程 `sig_blocked` 位图和 `SIG_IGN`。`SYS_SIGPROCMASK(39)`
  按 `SIG_BLOCK/SIG_UNBLOCK/SIG_SETMASK` 修改掩码，`SIGKILL/SIGSTOP` 位
  被强制清掉；被屏蔽信号留在 pending，解除后下一次返回 U-mode 投递。
  `SIG_IGN` 在投递时清 pending 并继续；F003.11 把该丢弃前移到生成时。
  `fork` 复制掩码，`exec` 保留掩码；
  `/sigtest` 增加 SIGTERM 忽略和 SIGINT block/unblock 两段。
- F003.7 增加无读端 pipe 的 `SIGPIPE(13)`：`pipe_write` 在 `readers==0` 时
  返回 `PIPE_NO_READER`，`SYS_FD_WRITE` 给当前进程置 `SIGPIPE` 并返回
  `EPIPE(-32)`；默认动作终止；F003.11 后被忽略的 SIGPIPE 不进入 pending。独立
  `/pipetest` 覆盖忽略和默认终止两段。
- F003.8 增加 `SYS_SIGSUSPEND(40)`：`a0` 是临时屏蔽字，内核保存旧掩码、
  原子替换、等待可投递的未屏蔽信号、恢复旧掩码并返回 -1。`SIG_IGN` 和默认
  忽略的 SIGCHLD 先清 pending，不打断等待；F003.11 后 ignored 不进入
  pending。独立 `/suspendtest` 由父进程给子进程发 SIGTERM/SIGINT，验证忽略
  信号、SIGINT handler 和掩码恢复。
- F003.9 增加 `SYS_SIGPENDING(41)`：`a0` 是用户栈上的 `u32 *`，内核写入
  `pending & sig_blocked` 并返回 0；空指针、越界指针或无效进程返回 -1。
  查询本身不消费；`SIG_IGN` 已在生成时丢弃，不会出现。`/sigtest` 新增
  `pending PASS`。
- F003.10 增加 `SYS_SIGWAIT(42)`：`a0=set`、`a1=u32 *sig`。集合必须非空且
  全部被当前屏蔽字覆盖；内核等待 `pending & set`，取走最低位信号、更新
  `last_sig` 并写回信号号，返回 0。屏蔽字不变，handler 不运行；其他可投递
  信号先返回 -1。独立 `/sigwaittest` 覆盖阻塞等待、立即取走和掩码保持。
- F003.11 收紧 `SIG_IGN`：发送时若目标 handler 已是忽略，就清同号 pending、
  记录 `last_sig` 后返回 0，不再置位；`sigaction` 改成 `SIG_IGN` 时也清掉
  已有 pending。`/pipetest` 在屏蔽 SIGPIPE 后触发无读端写，确认 blocked
  ignored pending 为 0。
- F003.12 给每个信号保存 flags，新增 `SYS_SIGACTION_FLAGS(43)` 和
  `SA_RESTART(1)`；旧 `SYS_SIGACTION(37)` 等价 flags=0。`SYS_FD_READ/WRITE`
  （已进入 `PIPE_WOULD_BLOCK`）、`SYS_WAIT`、`SYS_SLEEP` 和 TTY 行读遇到可
  投递信号时返回 `-3`；`SYS_SIGRETURN` 按该信号 flags 决定保留 `-3` 还是
  把 `sepc` 指回 `ecall`、恢复原始 `a0` 重执行。用户信号帧从 136 B 变为
  148 B；独立 `/restarttest` 用 SIGCHLD 打断 pipe read 验证两条路径。
- F003.13 增加 `SYS_SIGALTSTACK(44)` 和 `SA_ONSTACK(2)`。备用栈必须完全落在
  唯一可写的用户栈页 `0x81006000..0x81007000` 内，16 B 对齐、至少 256 B；
  `base=size=0` 关闭并可通过 `oldp` 回写旧区间。带 `SA_ONSTACK` 的 handler
  把 148 B 信号帧放到备用栈顶，`sigreturn` 恢复原 `sp`；未配置时回退普通栈。
  独立 `/altstacktest` 验证备用栈路径、`oldp` 和禁用后的回退。
- F003.14 增加 `PROCESS_STOPPED(6)`/`THREAD_STOPPED(5)`、`FORTUNA_SIGCONT(18)`
  和 `sched_stop_process/sched_continue_process`。`SYS_KILL` 的 19 立即把目标
  冻结，18 把 STOPPED 放回 READY 并投递 SIGCONT，9 先解冻再终止；SIGSTOP
  不进入 pending、不能注册 handler，SIGCONT 可注册 handler，DFL/IGN 忽略。
  `ps` 新增 `stopped`，shell `kill` 帮助列出 15/18/19。独立 `/stopconttest`
  覆盖冻结、PSTATE=6、恢复、再次冻结后 SIGKILL。
- F003.15 给 `struct process` 增加 `pgid/sid`，新进程默认 `pgid=sid=pid`，
  `fork` 继承父进程的组和会话。新增 `SYS_GETPGID(45)`、`SYS_SETPGID(46)`、
  `SYS_GETSID(47)`、`SYS_SETSID(48)`：查询只允许自己或直接子进程，`setpgid`
  拒绝会话组长、跨会话组和不存在的组，`setsid` 拒绝已是组长的进程。
  `SYS_KILL` 按有符号 PID 寻址：`pid>0` 单进程、0 当前组、`pid<0` 组 `-pid`；
  组发送要求同会话，跳过 ZOMBIE，至少投递一个才成功。独立 `/pgrptest`
  覆盖自建组、加入组、`setsid`、跨会话拒绝和整组 STOP/CONT/KILL。
- F003.16 增加 shell 输入重定向 `cmd < path`：保存 fd0，用 `FD_RDONLY` 打开
  已有可读文件，`dup2` 到 fd0，执行命令后恢复终端 stdin。`sink < /README`
  从文件读两行并打印 `redirect: fd0 <- /README`；`sink < /missing` 打印
  `redirect: not readable: /missing`。没有新增 syscall，复用 `SYS_DUP`/
  `SYS_DUP2`/`SYS_OPEN`。
- F003.17 把无读端 pipe 写的公开返回码从 -1 改为 `EPIPE(-32)`。默认 SIGPIPE
  仍终止；`SIG_IGN` 或屏蔽 SIGPIPE 时 `SYS_FD_WRITE` 返回 -32，`/pipetest`
  输出 `pipetest: ignore EPIPE`。host `test_fd` 直接断言 -32。
- F003.18 增加 `FD_APPEND(4u)` 和 shell `cmd >> path`。append 只允许与
  `FD_WRONLY/FD_RDWR` 组合，打开时 offset 设到 EOF；`fd_write` 走
  `vfs_append_node`，`vfs_append_node` 成功后递增 node size。`dup/dup2`
  复制 append，shell `dup2(fd,1)` 后 fd1 仍追加。`>>` 不 truncate、不建文件。
- F003.19 增加 `SYS_VFS_REMOVE(49)` 和 `user_vfs_remove()`。只删除已挂载
  `/disk/<name>` 的可写普通文件；目录项按 32 B 前移压缩，root size 缩短，
  目标 inode 清零，最后 `vfs_unregister()` 释放静态节点。`/unlinktest` 覆盖
  两个文件删一留一、删除后 reopen 失败、同名重建、目录/只读/不存在路径拒绝。
  VFS 节点上限扩到 20。
- F003.20 增加 `SYS_VFS_RENAME(50)` 和 `user_vfs_rename()`。只允许同层
  `/disk/<old>` 到 `/disk/<new>` 的可写普通文件，目标必须不存在；同名返回 0。
  成功时原地改写 32 B 目录项名称，不改变 inode、数据块、根目录大小或 inode
  表；`vfs_rename()` 在原静态槽内改节点名，不占额外容量。磁盘写失败时回滚
  VFS 名称。`/renametest` 覆盖旧名消失、内容/追加保留、目标冲突、同名 no-op、
  二次重命名和重启持久化；F003.20 时 ramfs 为 14 个文件，加磁盘 4 个共 18 槽。
- F003.21 增加控制终端会话和前台进程组。`tty.c` 保存
  `console_session/console_fg_pgrp`，PID 1 启动时认领 console；
  `SYS_TCGETPGRP(51)`/`SYS_TCSETPGRP(52)` 要求 fd 当前是 TTY，且调用者属于
  控制会话；`tcsetpgrp` 的目标组必须同会话且仍有活成员。`setsid` 后查询和
  设置返回 -1，跨会话组被拒绝。`/jobctltest` 覆盖自查询、非法 fd/pgid、
  子组建组后切换、子会话失败和跨会话设置失败。ramfs 加 `/jobctltest` 后为
  15 个文件，加磁盘 4 个共 19 槽，`VFS_MAX_NODES` 从 20 扩到 22。
- F003.22 修复 U-mode trap 的 `pad[1]` 多加 16 B 导致内核栈顶每次上漂、最终
  踩坏 `current_thread` 的 bug；F003.23 把 U-mode load/store/instruction page
  fault 转成 `SIGSEGV(11)`，默认终止、handler 可捕获，`/faulttest` 验收；
  F003.24 把栈页移到 `0x81005000..0x81005fff`，代码和栈之间留一页未映射
  guard，syscall 用户指针校验拒绝 guard，`/faulttest` 增加踩 guard 的子进程。
  F003.26 把代码扩到五页，guard 和栈再上移一页。
  ramfs 加 `/faulttest` 后为 16 个文件，加磁盘 4 个共 20 槽，`VFS_MAX_NODES`
  从 22 扩到 23。
- F003.25 增加 `SIGTSTP(20)`/`SIGTTIN(21)`/`SIGTTOU(22)`，默认动作改成停止；
  后台进程组读控制终端投 `SIGTTIN`、写投 `SIGTTOU`，前台组不受影响。
  `/ttictest` 验收后台读、后台写和 TSTP 停止；ramfs 加 `/ttictest` 后为
  17 个文件，加磁盘 4 个共 21 槽，`VFS_MAX_NODES` 仍是 23。
- F003.26 把用户代码从四页扩到五页：`VM_USER_CODE_SIZE=0x5000`，
  `VM_USER_CODE_END`/guard 为 `0x81005000`，用户栈为
  `0x81006000..0x81007000`。F003.26 当时 shell `.user` 仍为 16,336 B，
  余量从 48 B 增到 4,144 B；16 个进程槽的代码 BSS 再增 64 KiB。`/faulttest`
  改用栈顶 `0x81007000` 和 guard `0x81005000`，`/altstacktest` 改用
  `0x81006000`。
- F003.27 增加作业控制三层：`SYS_WAIT` 的 `a2` 接受
  `WUNTRACED(1)/WCONTINUED(2)`，分别返回 `0x40000000|sig` 和
  `0x20000000` 事件；`tcsetpgrp` 在后台调用且 SIGTTOU 未忽略、未屏蔽时
  投 `SIGTTOU` 并返回 -3；shell 用栈上 4 槽作业表跟踪 `spawn` 出的独立
  进程组，提供 `jobs/fg/bg`。`fg` 切前台、必要时 SIGCONT、等待停止或
  退出后收回终端；`jobs` 轮询并回收已退出作业。shell `.user` 增至
  19,040 B，五页 20,480 B 余 1,440 B；`jobctltest.bin` 3,653 B。
- syscall 还提供 VFS 枚举/读取/覆盖写/创建/追加/截断/删除/重命名、块缓存计数、
  tick、线程槽查询、`SYS_GETPID`、`SYS_THREAD_PID`、`SYS_PROC_STATE`、
  `SYS_PROC_BLOCKS`、`SYS_FORK`、`SYS_WAIT`、`SYS_PIPE`、`SYS_DUP`、
  `SYS_DUP2`、`SYS_PIPE_COUNT`、`SYS_KILL`、`SYS_SIG_PENDING`、
  `SYS_SIG_LAST`、`SYS_SLEEP`、`SYS_PROC_PPID`、`SYS_SIGACTION`、
  `SYS_SIGRETURN`、`SYS_SIGPROCMASK`、`SYS_SIGSUSPEND`、`SYS_SIGPENDING`、
  `SYS_SIGWAIT`、`SYS_SIGACTION_FLAGS`、`SYS_SIGALTSTACK`、
  `SYS_GETPGID`、`SYS_SETPGID`、`SYS_GETSID`、`SYS_SETSID`、
  `SYS_TCGETPGRP` 和 `SYS_TCSETPGRP`；F003.19 另加
  `SYS_VFS_REMOVE`，F003.20 另加 `SYS_VFS_RENAME`。
- `vfs.c` 提供 23 个静态节点；`ramfs.c` 注册十七个 `.rodata` 文件。
- `fortunafs.c` 解析 virtio-blk 上的 FortunaFS v1 镜像，把根目录注册到
  `/disk`；已有文件可在 size 内覆盖写，P4.4 增加创建空文件、追加/扩展、
  截断和 inode/目录回写，F003.19 增加目录项压缩和 inode 清零的普通文件删除，
  F003.20 增加原地改目录项名称的同层重命名，
  `mkffs.c` 生成 1 MiB 测试盘。
- `block_cache.c` 提供 8 槽写穿缓存，`SYS_BLOCK_STAT`/`cache` 可看计数。
- `drivers/virtio_blk.c` 接通 QEMU `virtio-blk-device` 的 legacy/modern MMIO，
  8 项队列，单次 512 字节扇区读或写。

F003.12 已补 `EINTR` 和 `SA_RESTART`，F003.13 已补备用信号栈，F003.14 已补
`SIGSTOP/SIGCONT`，F003.15 已补进程组/会话和组信号，F003.16 已补 shell
输入重定向，F003.17 已补无读端 `EPIPE(-32)`，F003.18 已补 `>>` 追加重定向，
F003.19 已补普通文件删除，F003.20 已补同层重命名，F003.21 已补控制终端会话
和前台组查询/设置，F003.22 已修 U-mode trap 栈顶漂移，F003.23 已把 U-mode
页错误转成 `SIGSEGV`，F003.24 已补用户栈 guard，F003.25 已补后台 TTY 读写
拦截和 `SIGTTIN/SIGTTOU/SIGTSTP` 默认停止；F003.26 已把用户代码扩到五页；
F003.27 已补 `wait` 的 STOPPED/CONTINUED 事件、`tcsetpgrp` 后台检查和 shell
`jobs/fg/bg`。F003 剩余是终端行规程 Ctrl-Z、完整 POSIX 作业控制，以及多段
管道。页错误下一步是 COW 和按需分页；shell `.user` 为 19,040 B，五页 20 KiB
余 1,440 B。P4.5 还剩块位图和根目录 inode 回收，可以独立推进。

## 当前文件

```text
src/kernel/fortuna/
├─ main.c
├─ sched.c / sched.h
├─ trap.c / trap.h
├─ sbi.h
├─ vm.c / vm.h
├─ syscall.c / syscall.h
├─ fd.c / fd.h
├─ pipe.c / pipe.h
├─ tty.c / tty.h
├─ vfs.c / vfs.h
├─ ramfs.c / ramfs.h
├─ fortunafs.c / fortunafs.h
├─ block_cache.c / block_cache.h
├─ mkffs.c
├─ process.c / process.h
├─ test_process.c
├─ test_fd.c
├─ test_vfs.c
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
   ├─ lib.h
   ├─ shell.c
   ├─ exec.c
   ├─ sigtest.c
   ├─ pipetest.c
   ├─ suspendtest.c
   ├─ sigwaittest.c
   ├─ restarttest.c
   ├─ altstacktest.c
   ├─ stopconttest.c
   ├─ pgrptest.c
   ├─ unlinktest.c
   ├─ renametest.c
   ├─ jobctltest.c
   ├─ faulttest.c
   ├─ ttictest.c
   ├─ user.ld
   └─ README.md
```

阅读顺序：本页 → [design.md](design.md) → [usage.md](usage.md) → [任务记录](../kernel/fortuna-tasks.md)。
