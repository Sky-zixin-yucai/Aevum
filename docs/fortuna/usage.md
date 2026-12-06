# Fortuna 使用

P2.2.2 + P4.4 + P5.0 + F002.1 + F002.2 + F003.1 + F003.2 + F003.3 + F003.4 + F003.5 + F003.6 + F003.7 + F003.8 + F003.9 + F003.10 + F003.11 + F003.12 + F003.13 + F003.14 + F003.15 + F003.16 + F003.17 + F003.18 + F003.19 + F003.20 在 QEMU 的 RV32 `virt` 机器上通过 OpenSBI 启动。内核 S-mode，
shell 运行在 U-mode，通过 syscall 读终端、访问 ramfs 和 `/disk`，并能用 `exec`
装入第二个 U-mode 程序；带盘启动时 virtio-blk 上的 FortunaFS 挂到 `/disk`，
支持已有文件覆盖写、创建空文件、追加/扩展和截断，中间隔一层 8 槽写穿块缓存。
F002.1 之后 shell 绑定 PID 1，fd 表属于进程而不是内核全局单表；F002.2 让
进程状态跟随线程 READY/RUNNING/BLOCKED/ZOMBIE，并记录进入 BLOCKED 的次数；
F003.1 给每个进程独立 Sv32 页表，接通 `fork`/`wait`、子进程回收和每线程内核栈；
F003.2 增加匿名 pipe、`dup2`、`|` 管道和 `>` 输出重定向；F003.3 增加 pending
位图、`kill` 默认终止、SIGCHLD 和 shell `spawn/kill/wait/sig`；F003.4 增加
父进程退出时的直接子进程 reparent、`ppid` 和 `orphan`；F003.5 增加
`SYS_SIGACTION/SYS_SIGRETURN` 和独立 `/sigtest` 用户信号 handler 测试；
F003.6 增加每进程信号屏蔽字、`SIG_IGN` 和 `SYS_SIGPROCMASK`；F003.7 增加
无读端 pipe 的 `SIGPIPE(13)` 投递和独立 `/pipetest`；F003.8 增加
`SYS_SIGSUSPEND(40)` 的原子等信号和独立 `/suspendtest`；F003.9 增加
`SYS_SIGPENDING(41)` 的 blocked pending 查询；F003.10 增加
`SYS_SIGWAIT(42)` 的阻塞等待和原子取走，以及独立 `/sigwaittest`；F003.11 让
`SIG_IGN` 在信号生成时丢弃并清理已 pending 的同号信号；F003.12 增加
`EINTR(-3)`、`SYS_SIGACTION_FLAGS(43)` 和 `SA_RESTART`，独立 `/restarttest`
验证阻塞 pipe read 的返回与自动重执行；F003.13 增加 `SYS_SIGALTSTACK(44)` 和
`SA_ONSTACK`，独立 `/altstacktest` 验证备用栈和普通栈回退；F003.14 增加
`SIGSTOP/SIGCONT` 和 STOPPED，独立 `/stopconttest` 验证冻结、`ps` 状态、
恢复和冻结后 SIGKILL；F003.15 增加 `pgid/sid`、四个进程组/会话 syscall 和
组信号，独立 `/pgrptest` 验证组身份、会话隔离和整组 STOP/CONT/KILL；
F003.16 增加 shell `cmd < path` 输入重定向，`sink < /README` 从文件读 stdin；
F003.17 把无读端 pipe 写的公开返回码从 -1 改为 `EPIPE(-32)`，忽略或屏蔽
SIGPIPE 时可区分 EPIPE 与普通失败；F003.18 增加 `cmd >> path` 追加重定向和
`FD_APPEND`，`dup2` 后 fd1 仍追加；F003.19 增加 `SYS_VFS_REMOVE(49)`，
`/unlinktest` 验收普通文件删除、目录项压缩和同名重建；F003.20 增加
`SYS_VFS_RENAME(50)`，`/renametest` 验收同层重命名、内容保持和重启持久化；
F003.21 增加控制终端会话和前台进程组，`/jobctltest` 验收前台组切换、跨会话
拒绝和 `setsid` 后失去控制终端；F003.25 增加 `SIGTSTP/SIGTTIN/SIGTTOU`
默认停止和后台 TTY 读写拦截，`/ttictest` 验收后台读、后台写和 TSTP。
F003.28 把 pipe 读从一拍轮询改成事件阻塞：进程用 `wait_kind/wait_obj` 登记
在等哪个对象的哪类事件，写者写成功后唤醒该管道的读者；兜底 20 拍只防丢事件。
`SYS_SCHED_WAIT_STATS(60)` 导出事件唤醒与兜底唤醒次数，独立 `/waittest` 让
读端先阻塞、写端每 10 拍写一字节，24 轮验收 `event 24 timeout 0`。

同一机制扩到写端和控制台：写端在管道满时挂到 `SCHED_WAIT_PIPE_WRITE`，读者
读走数据后唤醒它；`close` 任一端会双向唤醒，让另一端重查 EOF/EPIPE。控制台读
由 `tty_input`/`tty_break` 在收到字节时唤醒，raw 模式下仍保留一拍轮询，因为
VTIME 的定时精度就是一个拍。控制台的兜底单独放宽到 `SCHED_WAIT_TTY_TIMEOUT`
（200 拍 / 2 s）——它的唤醒源是可靠的 UART RX 中断，不需要按 pipe 的短窗口
防丢事件，空闲时也就不会每 200 ms 空转一次。
`/waittest` 因此加了一段写端验收：写端一次写 96 字节（大于 64 字节容量），
读者先睡 10 拍再消费，实测 `read event 24 timeout 0 write event 2 timeout 0`。
F003.29 接出优先级：`SYS_GETPRIORITY(61)` 与 `SYS_SETPRIORITY(62)`，a0 是 pid
（0 表示自己），set 再带 a1 = priority。只有自己和自己直接子进程可读写，范围
0..23——24 是 RT 类的起点，普通进程不能把自己提到控制环前面。fork 继承父线程
当前值；改完就绪线程立刻按新权重重新入队，运行中的线程下一个 tick 按新权重
记账，阻塞的线程醒来入队时用新值。fair 的权重同时从 `1 << (priority >> 3)`
改成 `1 << (priority >> 2)`：用户态只有 0..23，按 3 位分组会让 0..7 全落在
同一档，`setpriority` 就没有可观测差别。独立 `/priotest` 覆盖 23/0 往返、
24/255/256 拒绝（256 用来卡“先转 u8 再判界”的截断）、外部 pid 拒绝、
fork 继承 12、子改自己 5 和父改子 16。
F003.30 把优先级换成可量的份额：`SYS_PROC_CPU_TICKS(63)`，a0 是 pid（0 表示
自己），返回该进程累计跑过的拍数，权限和优先级一致（自己或直接子进程）。账本
是 `struct process.utime`，`sched_tick` 在 `is_table_thread` 分支里每拍加一；
字段放在 `sig` 之后，`process_payload_reset` 会连同其他进程态一起清零，fork
出的子进程从 0 起算。`/prioexp` 用它验权重：父进程先取 `user_ticks() + 400`
当绝对 deadline，再 fork 两个纯 CPU 子进程，各自 `setpriority` 后算到 deadline，
读自己的 utime 经各自管道回传，份额 = A / (A + B)。窗口内只有一个人在跑，两者
相加就是窗口长度，份额可以直接和权重比。权重是 `1 << (priority >> 2)`，16→16、
8→4、0→1，对应 50.0%、20.0%、5.9%；两轮实测 `200/200 50.0%`、`80/320 20.0%`、
`24/376 6.0%`，第三组那 0.1 个百分点来自拍粒度（400 拍按 17 份分，每份 23.5 拍）。
写用户程序的约束也在这里踩到一条：`.bss` 和代码落在同一页，那页是只读映射，
写它就是 store page fault（实测 stval 正好等于 `.bss` 地址），所以用户程序不放
可写全局，需要留住的中间结果用 `asm volatile` 挡优化——但优化器会把死循环里的
递推整个删掉，`asm volatile` 只保住最后一次结果，真要压住循环得用 `volatile`
局部。给 `.bss` 找一页可写内存试过一版：独立数据页要么占代码区剩下的页，要么
把栈后挪一页。前者的地址 0x81001000 与 shell 的代码重叠（shell 超过 4 KB），
一 exec 就 instruction page fault；后者要连带改 altstacktest、faulttest 和三条
host 断言里的栈地址。收益只是一句「可以用全局变量」，代价是布局级改动，不在
这一刀里做。
F003.31 看 I/O 型进程要不要优先级补偿：`/mixexp` 让一个纯 CPU 子进程吃满 400
拍窗口，另一个子进程每轮 `sleep(1)` 再回来干几十微秒的活，后者是 I/O 型的形状。
四组只改后者的优先级（0/16/20/23），实测 `worst wait` 全是 1 拍、轮数全是 399、
CPU 拍数全是 0——优先级完全不影响 I/O 型进程的唤醒响应。原因是 fair 的
`vruntime` 只在运行时按 `64/weight` 增长，睡眠期间不记账，醒来的实体 `vruntime`
必然最小，`sched_policy_pick` 只能选它；权重只改斜率，改不了「谁更小」。所以
优先级买到的是「同时就绪时的时间份额」，不是「醒得快」。这也是 2.2 那组份额
必须在两者都醒着的前提下测的原因。
F003.32 补上时间片。改造前 `sched_tick` 结尾无条件 `need_resched = 1`，即每拍
（10 ms）重选一次，名义上没有片、实际是 1 拍片；而 `sched_policy_pick` 是取走
语义，每拍重选都要把线程从 RT 队列或 fair 堆里弹出再插回去，不是零成本。
`struct thread.reserved` 改名 `slice_left`，非 RT 线程每拍减一，减到 0 记一次
`slice_expire_count` 并让位；`SCHED_SLICE_TICKS` 取 4 拍（40 ms）。
只加片长会伤唤醒：RT 控制环用 `thread_sleep(1)`，每拍都醒，一醒就把正在跑的
fair 换掉，片长退化成「累计四拍」。于是加 `preferred_fair`——被 RT 打断的 fair
保留剩余片，RT 让位后把它接回来——但 RT 每拍醒也走同一条路，`sched_request()`
里清 `preferred_fair` 等于没加，而在 `thread_yield()`/`sched_wake_waiters()` 里
清又会让 I/O 型进程等满整片。最后落成两张表：`sched_rt_preempts()` 只看 RT 位图，
决定要不要为 RT 让位；`wake_mask` 记本拍新醒的 fair，`pick_next` 在 RT 不在时
先按 `vruntime` 从这张表里挑最欠账的那个，销掉它自己那一位再回落到
`preferred_fair`。逐位销账是关键：同一拍醒来的不止一个（memoria 10 Hz 的唤醒
常和 I/O 型进程撞在同一个拍），一次只销一位，否则第二个醒来的又被 `preferred`
压到片耗尽。
F003.33 把这套变化做成可读的数据：`SYS_SCHED_STATS(64)`，a0 选计数——0 真切换、
1 fair 之间换人、2 片耗尽、3 唤醒抢占、4 tick 唤醒。`/prioexp` 在三次测量前后
各打一行，`/mixexp` 四个窗口收尾后一起打。用 `SCHED_SLICE_TICKS = 1` 做基线，
1200 拍窗口里 fair 换人 934 次、片耗尽 1200 次；改 4 拍后 fair 换人 520 次、
片耗尽 300 次，真切换总数 2614 没变——总切换率由 RT 环的 100 Hz 负载决定，片只
降低 fair 之间换人的频率。份额是 `196/204 49.0%`、`80/320 20.0%`、
`24/376 6.0%`，第一组偏离对半的 4 拍是唤醒抢占放别人进来跑掉的；`/mixexp` 四组
回到 `rounds 396 worst wait 1`（比无片时的 399 少 3 轮，是两个进程同拍醒来的那
几次各让了一拍）。RT 环 `miss=0 overrun=0`。

## 构建与启动

```bash
cd src/kernel/fortuna
make
make run
make disk       # mkffs 生成 build/rv32/disk.img
make run-disk   # 挂 virtio-blk 启动
```

等价启动命令：

```bash
qemu-system-riscv32 -machine virt -m 128M -nographic -bios default \
  -kernel build/rv32/kernel.elf
```

预期输出开头：

```text
Fortuna S-mode boot
shell ready
Fortuna user shell (U-mode)
fortuna>
```

`Fortuna user shell (U-mode)` 由用户程序输出，说明 U-mode 和 `SYS_WRITE` 已工作。

## FortunaFS 挂载、覆盖写与创建

`make disk` 用 host 端 `mkffs.c` 生成 1 MiB 的 `build/rv32/disk.img`：

```text
sector 0  superblock（magic FFS1、version 1、根 inode）
sector 1  16 个 32 字节 inode
sector 2  根目录块
sector 3+ 文件数据
```

镜像里是 `hello.txt`（991 B，2 块）、`long.txt`（1520 B，3 块）、
`README`（480 B，1 块）和 `scratch.txt`（128 B，1 块，供覆盖写测试）。
`make run-disk` 用
`-drive file=build/rv32/disk.img,if=none,format=raw,id=hd0` 和
`-device virtio-blk-device,drive=hd0` 挂盘。预期多出：

```text
virtio-blk: base 0x10008000 v1 sectors 2048
fortunafs: mounted /disk, files 4
```

`files 4` 是 `make disk` 干净镜像的计数；P4.4 `touch` 后会增长。

QEMU 默认走 legacy MMIO，打印 `v1`；加
`-global virtio-mmio.force-legacy=false` 走 modern，打印 `v2`。两种路径都
读同一份 FortunaFS，`ls` 都能看到 `/disk/...`；覆盖写、创建、追加和截断
也都验证过。

`write` 覆盖写只允许落在已有文件大小内，不创建、不扩展、不截断、不修改
inode；创建/追加/截断走 P4.4 的三个新命令：

```text
fortuna> write /disk/scratch.txt P4.3 persistent write
write: 21 bytes
fortuna> cat /disk/scratch.txt
P4.3 persistent write
fortuna> cache
cache hits 9 misses 4 writes 1 pipes 0
```

`write /disk/long.txt @500 ...` 从 offset 500 开始，跨 512 B 块边界；写穿完成
后重启 QEMU，`cat /disk/scratch.txt` 仍能看到新内容。`cache` 打印块缓存命中、
缺失和写穿次数；无盘时计数为 0。

P4.4 增加 `touch`、`append` 和 `truncate`。`touch` 只创建 `/disk/<name>` 下
一层空文件；`append` 从当前 size 扩展，缺块时扫描 inode 直接块引用找空闲
块；`truncate` 只允许收缩，重写 inode 的 size/blocks/direct，不清零被释放块。

```text
fortuna> touch /disk/demo.txt
touch: created /disk/demo.txt
fortuna> append /disk/demo.txt hello
append: 5 bytes
fortuna> cat /disk/demo.txt
hello
fortuna> cache
cache hits 64 misses 3 writes 5 pipes 0
fortuna> truncate /disk/demo.txt 3
truncate: 3 bytes
fortuna> cat /disk/demo.txt
hel
fortuna> cache
cache hits 68 misses 3 writes 6 pipes 0
```

创建会写空 inode、根目录项和 root inode size；追加写数据块后再写 inode。
退出 QEMU 后不重新生成镜像，再次启动 `cat /disk/demo.txt` 仍是 `hel`，
`fortunafs: mounted /disk, files 5`，说明目录项和截断后的 inode 都已持久。
单文件最大 2048 B；追加超过上限返回失败，原文件大小不变。`touch` 遇到重名、
VFS 节点满、根目录满或无盘时返回 `touch: failed (...)`。

P5.0 的 fd 路径可以直接用现有命令验证：

```text
fortuna> cat /disk/long.txt
...
fortuna> write /disk/scratch.txt @64 AB
write: 2 bytes
fortuna> cat /disk/scratch.txt
...
```

`cat` 走 `SYS_OPEN`、`SYS_FD_READ`、`SYS_CLOSE`，由内核 fd offset 连续读到
EOF；`write` 走 `SYS_OPEN`、`SYS_FD_SEEK`、`SYS_FD_WRITE`、`SYS_CLOSE`。
`write /disk/scratch.txt @128 Z` 在文件末尾之外返回失败，`write /README x`
在只读 ramfs 上返回失败，`cat /missing` 返回 no such file。无盘时
`cat /README`、`cat /missing` 和 `ps` 仍正常，不会进入 fd 空指针路径。
`make test` 除 F001/F002.1/F002.2 进程单测外，还会跑 `fortuna fd tests: OK`，
覆盖 fd 分配、越界、重复关闭、关闭后读、两个 fd 表互不共享 offset 和槽位，
以及进程进入 BLOCKED 时递增 `blocks`。`fortuna vfs tests: OK` 来自
`test_vfs.c`，F003.19/F003.20 覆盖注册、查找、注销、槽复用、改名、目标冲突、
满容量拒绝和全量注销。F003.1 新增父子关系、退出码、ZOMBIE
解绑和释放后父指针失效断言。F003.2 增加 pipe 基本读写、64 B 满/空、
`PIPE_WOULD_BLOCK`、写端关闭 EOF、读端关闭写失败、fork 式 `fd_table_clone`
引用计数、`dup/dup2` 和 `fd_table_close_all` 后 pipe 计数归零断言。F003.3
增加 pending 置位/清除、最低位投递、非法信号、ZOMBIE 拒绝和父子发送权限断言。

F002.1/F002.2 的进程绑定和状态可以直接看：

```text
fortuna> ps
PID TID PRI TSTATE PSTATE BLK
0 0 0 READY UNUSED 0
1 1 7 RUNNING RUNNING 47
fortuna> uptime
ticks ...
fortuna> ps
PID TID PRI TSTATE PSTATE BLK
0 0 0 READY UNUSED 0
1 1 7 RUNNING RUNNING 141
fortuna> pid
pid 1
```

`ps` 的 PID 来自线程槽绑定的进程；idle 线程没有进程，PID 和 PSTATE 显示 0/
UNUSED。BLK 是进程进入 BLOCKED 的累计次数；TTY 空队列每 10 ms 阻塞轮询一次，
所以输入等待越久，数字越大。`exec /exec` 仍复用 PID 1 和原 fd 表，不创建新进程。

F003.1 的 `fork` 可以直接验证父子进程、阻塞 `wait` 和栈隔离：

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

子进程打印 `child: pid 2` 后以 7 退出；父进程打印子 PID，在 `SYS_WAIT` 里阻塞
等待，回收后打印退出码。`fork` 用栈上 `volatile long guard` 做隔离检查：父进程
写 `0x1234`，子进程改成 `0x5678`，父进程复查仍为 `0x1234`，所以输出
`stack isolated`。回收后 `ps` 只剩 idle 和 shell，子线程槽、页表和 PCB 都已释放。
再执行一次 `fork` 会得到 PID 3，证明进程槽和 PID 在复用。

F003.2 的管道和输出重定向，以及 F003.16 的输入重定向：

```text
fortuna> cat /README | sink
This image has no block device yet.
Files live in kernel .rodata via ramfs.
pipe: pid 2 code 0
fortuna> cache
cache hits 4 misses 3 writes 0 pipes 0
fortuna> cat /README > /disk/hello.txt
redirect: fd1 -> /disk/hello.txt
fortuna> cat /disk/hello.txt
This image has no block device yet.
Files live in kernel .rodata via ramfs.
ed in kernel .rodata.
...
fortuna> sink < /README
This image has no block device yet.
Files live in kernel .rodata via ramfs.
redirect: fd0 <- /README
```

`|` 只支持一段，右侧必须写 `sink`：内核创建 pipe 后 `fork`，子进程关闭读端，
把写端 `dup2` 到 fd1，关闭原来的写 fd，然后执行左侧内建命令；父进程关闭写端，
把读端 `dup2` 到 fd0，执行 `sink` 一直读到 EOF，再 `wait` 子进程。`/README`
有 76 B，超过 64 B 管道容量，子进程会写满阻塞，父进程读取后继续，所以这条
命令同时验证了 pipe 阻塞、唤醒和 EOF。`cache` 的 `pipes` 来自
`SYS_PIPE_COUNT`，管道对象在两端关闭后回到 0。

`cmd > path` 是输出重定向：shell 先 `dup(1)` 保存 stdout，打开目标文件，
`dup2` 到 fd1，执行命令后恢复 stdout。目标必须是已有可写文件，写入从 offset 0
开始，但不 truncate，所以旧文件尾部会保留；`cat /README > /README` 会打印
`redirect: not writable: /README`，因为 ramfs 只读。`>` 不解析引号。

`cmd >> path` 是追加重定向：shell 用 `FD_WRONLY|FD_APPEND` 打开已有可写文件，
`dup2` 到 fd1，命令后恢复 stdout。append fd 的 offset 在打开时设到 EOF，
`fd_write` 走 `vfs_append_node`，所以旧内容保留、新内容接在末尾。示例：

```text
fortuna> ls
...
/disk/hello.txt  991 bytes
fortuna> echo APPEND-MARK >> /disk/hello.txt
redirect: fd1 >> /disk/hello.txt
fortuna> ls
...
/disk/hello.txt  1005 bytes
fortuna> cat /disk/hello.txt
...
APPEND-MARK
```

`>>` 同样不创建文件、不 truncate，目标只读时打印
`redirect: not writable: /README`。

`cmd < path` 是输入重定向：shell 先 `dup(0)` 保存 stdin，打开已有可读文件，
`dup2` 到 fd0，执行命令后恢复终端 stdin。`sink` 从 fd0 读到 EOF，所以
`sink < /README` 把 README 两行送到 `sink`，再打印 `redirect: fd0 <- /README`；
路径不存在或不可读时打印 `redirect: not readable: /missing`。`<` 同样不解析
引号，也不支持重定向组合。

F003.19 的删除没有 shell 命令，用独立 `/unlinktest` 验收。先创建
`/disk/unlink_a.txt` 和 `/disk/unlink_b.txt`，各写 4 B；删除 A 后重新打开 A
必须失败，B 仍可读到 `BBBB`，用于验证中间目录项前移；再删 B 并检查不可见。
随后对 `/disk/unlink.txt` 做创建、追加、删除、同名重建和再删除。无盘启动时
第一段创建失败并打印 `unlinktest: pair create FAIL`，不 panic。

```text
fortuna> exec /unlinktest
unlinktest: start
unlinktest: pair PASS
unlinktest: remove PASS
unlinktest: finish PASS
```

带盘运行前后 `ls` 都不应出现 `unlink.txt`、`unlink_a.txt`、`unlink_b.txt`；
删除会持久到镜像，重启后不复活。目录 `/disk`、ramfs 的 `/README` 和不存在
路径都被拒绝。删除不检查打开 fd，旧 fd 在删除后读写返回 -1。

F003.20 的重命名也没有 shell 命令，用独立 `/renametest` 验收。程序先把
`/disk/rename_a.txt` 写成 4 B `AAAA`，改名到 `rename_b.txt` 后检查旧名不可
打开、新名可读，再追加 `BB` 确认底层文件和 offset 未丢；随后测试同名 no-op、
目标已存在时拒绝且源文件保持可读、删除目标后再次改名。最后把 4 B `KEEP`
改成 `/disk/rename_final.txt` 留在盘上，供重启后检查。

```text
fortuna> exec /renametest
renametest: start
renametest: pair PASS
renametest: persist PASS
renametest: finish PASS
```

改名后 `ls` 只列出新名，旧名消失；重启后仍只有新名，`cat` 内容仍是 `KEEP`。
无盘启动时第一段创建失败并打印 `renametest: create FAIL`，不 panic。
目标已存在、源不存在、目录 `/disk`、ramfs `/README` 和带 `/` 的嵌套路径都
返回 -1。改名不改变 inode、数据块、根目录大小，也不占额外 VFS 槽。

F003.21 的控制终端没有 shell 命令，用独立 `/jobctltest` 验收。程序先查询
fd0/fd2 的前台组等于 shell 的 `pgid`，越界 fd、pipe fd、`pgid=0` 和 9999
都失败；再 fork 子进程 A 自建组，父进程把前台组切到 A，A 通过 pipe 被放行后
看到自己的组，父进程再切回。第二个子进程 B `setsid()` 后查询和设置都返回
-1，父进程跨会话设置也失败。带盘和无盘输出相同。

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

前台组只在 PID 1 的控制会话内有效；`setsid` 后 `sid` 不再等于 console 会话。
F003.27 增加两条后台 `tcsetpgrp` 用例：SIGTTOU 默认时后台子进程被停住，
前台组不变；SIGTTOU 被屏蔽时允许切前台组，子进程正常退出。

F003.25 用独立 `/ttictest` 验收三个作业控制信号，执行后 shell 被替换，
每个测试都要单独起一轮 QEMU：

```text
fortuna> exec /ttictest
ttictest: start
ttictest: TTIN PASS
ttictest: TTOU PASS
ttictest: TSTP PASS
ttictest: PASS
```

TTIN 子进程自建组后读 fd0，第一次读返回 -3 并停在 PSTATE 6；父进程
`SIGKILL` 后 `wait` 得到 `0x80000009`。TTOU 子进程自建组后写 fd1，第一次写
返回 -3 并停住；父进程切前台组并 `SIGCONT`，子进程重试写成功后通过 pipe
回报。TSTP 子进程被父进程 `kill(20)` 停住，`SIGCONT` 后 `SIGTERM` 终止，
`wait` 得到 `0x8000000f`。`/sigtest`、`/stopconttest`、`/jobctltest`、
`/faulttest`、`/altstacktest` 在本内核上回归通过。

F003.27 的 shell 作业表（4 槽）：

```text
fortuna> spawn
spawn: pid 2 job 1
fortuna> jobs
1 pid 2 running
fortuna> kill 2 19
kill: pid 2 sig 19
fortuna> jobs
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

`spawn` 的子进程自建进程组，约 12 秒后退出，所以 `jobs` 会轮询 PSTATE：
退出作业被 `wait` 回收并释放槽，停止作业显示 `stopped`。`fg` 把作业组
切到前台，若已停止则先 SIGCONT，等它退出或再次停止后把终端还给 shell；
`bg` 只恢复停止作业，running 作业报 `bg: running`。作业表满时第 5 个
`spawn` 报 `spawn: job table full`。这一轮实跑只观察到“stopped 作业 fg
后继续运行到退出”的 `fg: done` 分支；`fg: stopped` 依赖另一次停止，
本轮没有在 shell 里复现，STOPPED 返回码由 `/stopconttest` 和
`/jobctltest` 验证。

F003.3 的信号和等待：

```text
fortuna> spawn
spawn: pid 2 job 1
fortuna> ps
PID TID PRI TSTATE PSTATE BLK
0 0 0 READY UNUSED 0
1 1 7 RUNNING RUNNING 93
2 2 7 BLOCKED BLOCKED 1
fortuna> kill 2 15
kill: pid 2 sig 15
fortuna> ps
2 2 7 ZOMBIE ZOMBIE 1
fortuna> wait 2
wait: pid 2 code 2147483663 sig 15
fortuna> sig
sig: pending 0 last 17
```

`spawn` 的子进程以 120 次 `SYS_SLEEP(10)` 分段睡约 1200 tick，在 `ps` 里是
BLOCKED；F003.27 起还会打印作业号并用独立进程组登记。`kill 2 15`
只允许父进程给自己的直接子进程发信号，目标会被唤醒；子进程在返回 U-mode
前看到 pending SIGTERM，按默认动作终止，退出码是 `0x8000000f`
（2147483663），`wait` 解码为 `sig 15`。再 `spawn` 一次得到 PID 3，
`kill 3 2` 用 SIGINT 验证同样路径，退出码为 `0x80000002`。子进程退出会给
父进程置 SIGCHLD，`wait` 回收时清掉 pending；`sig` 仍显示 `last 17`，
因为刚刚处理过 SIGCHLD。

F003.4 的孤儿收养：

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
fortuna> ps
PID TID PRI TSTATE PSTATE BLK
0 0 0 READY UNUSED 0
1 1 7 RUNNING RUNNING 247
```

`orphan` 用匿名 pipe 让父进程等到子进程 fork 出孙进程：无参数时子进程
`exit(0)`，有参数时父进程用 `kill(child, sig)` 终止子进程；两条路径都会让
孙进程被 PID 1 收养。父进程 `wait` 掉子进程后按 `ppid==1` 找到孙进程，
打印 `ppid 1`，再发 SIGINT 并 `wait`，退出码为 `0x80000002`
（2147483650）。`ppid 1` 显示 shell 自己没有父进程；最后 `ps` 只剩 idle
和 shell，说明子进程槽和孤儿都被回收。`BLK` 是进入 BLOCKED 的次数，随
tick 抖动，不是固定值。

F003.5 的用户信号 handler 用独立程序验收：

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

`sigtest` 先拒绝 `SIGKILL`、信号 0 和 handler 外的 `sigreturn`；注册
`SIGTERM(SIG_IGN)` 后给自己发送 SIGTERM，确认进程不终止且 pending 清零。
再注册 SIGINT handler，用 `SIG_BLOCK` 屏蔽 SIGINT，`kill(self, SIGINT)` 后
handler 不运行、pending 只有 SIGINT 位；`SIG_UNBLOCK` 后 handler 在返回
U-mode 时运行，并清空 pending。随后才是 F003.5 的 SIGINT 延迟投递和
SIGCHLD handler 两段。其中 `pending PASS` 是 F003.9 的 `SYS_SIGPENDING`
检查：先验证空指针返回 -1，再用用户栈指针读回屏蔽中的 SIGINT 位。
`exec /sigtest` 会替换 shell，测试结束后没有提示符；
无盘、legacy v1 和 modern v2 三种启动都通过。

F003.7 的 `SIGPIPE` 用独立程序验收，避免 `sigtest` 超过 `SYS_EXEC` 的
4092 B 正文上限；另起一轮 QEMU：

```text
fortuna> exec /pipetest
pipetest: ignore EPIPE
pipetest: default
```

`pipetest` 先在父进程把 `SIGPIPE` 设为 `SIG_IGN`，再屏蔽 SIGPIPE 后关闭 pipe
读端并写，确认返回 `EPIPE(-32)` 且 blocked pending 立即为 0；解除屏蔽后仍为
0。再 `fork` 子进程，子进程关闭读端、把 `SIGPIPE` 设为 `SIG_DFL` 后写，父进程
关闭两端并 `wait`，确认退出码 `0x8000000d`（`sig 13`）。本轮在无盘启动下验证；
带盘 legacy/modern 路径没有逐项重跑。

F003.8 的 `SIGSUSPEND` 用独立 `/suspendtest` 验收，另起一轮 QEMU：

```text
fortuna> exec /suspendtest
suspendtest: PASS
```

`suspendtest` 的父进程先睡 20 tick，然后给 `fork` 子进程发 SIGTERM 和
SIGINT；子进程把 SIGTERM 设为 `SIG_IGN`、屏蔽 SIGTERM 后调用
`user_sigsuspend(0)`。SIGTERM 不进入 pending、不结束等待；SIGINT handler
运行后 `SIGSUSPEND` 返回 -1，子进程再检查 pending 0、`last SIGINT` 和旧
屏蔽字里的 SIGTERM 位，最后 `exit 0`。父进程 `wait` 到 0 才打印 PASS。
无盘、legacy 和 modern 三种启动都通过。

F003.10 的 `SIGWAIT` 用独立 `/sigwaittest` 验收，另起一轮 QEMU：

```text
fortuna> exec /sigwaittest
sigwaittest: wait PASS
sigwaittest: take PASS
sigwaittest: mask PASS
sigwaittest: PASS
```

父进程 `fork` 后睡 20 tick，再给子进程发 SIGINT。子进程先验证空集合、
未屏蔽集合和空输出指针都返回 -1；再把 SIGINT 加入屏蔽字，验证坏栈指针
返回 -1，然后阻塞在 `sigwait` 中，等到父进程的 SIGINT 后取走它。第二段
由子进程给自己发 SIGINT，验证已有 pending 的立即取走。两段都检查 pending
清零、`last SIGINT`、handler 未运行；最后读回屏蔽字，确认仍是原来的 SIGINT
位。无盘、legacy 和 modern 三种启动都通过。

F003.12 的 EINTR 与 `SA_RESTART` 用独立 `/restarttest` 验收，另起一轮 QEMU：

```text
fortuna> exec /restarttest
restarttest: start
restarttest: handler
restarttest: EINTR PASS
restarttest: handler
restarttest: SA_RESTART PASS
restarttest: PASS
```

父进程先在 pipe read 上阻塞；子进程睡 5 tick 后关闭写端并退出，内核向父进程
投递 SIGCHLD。flags=0 时第一次 read 返回 -3、handler 运行一次，第二次 read
读到 EOF 0；`SA_RESTART` 时同一个 read 在 handler 返回后自动重执行并读到 0。
两段各打印一次 handler，说明没有重复投递。无盘、legacy 和 modern 三种启动
都通过；`/sigtest`、`/pipetest`、`/suspendtest`、`/sigwaittest` 其余回归仍通过。

F003.13 的备用信号栈用独立 `/altstacktest` 验收，另起一轮 QEMU：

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

程序把 SIGINT handler 注册为 `SA_ONSTACK`，配置
`0x81006000 + 0x800` 的备用栈；handler 根据 148 B 信号帧地址判断实际栈，
把 `sigreturn` 恢复的 `a0` 写成不同标记。随后 `sigaltstack(0,0,&old)`
关闭并确认旧区间，再发 SIGINT，handler 必须退回普通栈。无盘、legacy 和
modern 三种启动都通过。

F003.14 的冻结/恢复用独立 `/stopconttest` 验收，另起一轮 QEMU：

```text
fortuna> exec /stopconttest
stopconttest: start
stopconttest: child running
stopconttest: stopped PASS
stopconttest: wait stopped PASS
stopconttest: wait cont PASS
stopconttest: child SIGCONT handler
stopconttest: cont PASS
stopconttest: kill stopped PASS
stopconttest: PASS
```

父进程先等子进程装好 SIGCONT handler 并写同步字节，再 `kill(pid, 19)`；
睡 3 tick 后按线程槽读 `PSTATE`，必须为 6（STOPPED）。F003.27 起子进程改为
无限 `sleep(10)`，父进程用 `WAIT_WUNTRACED` 收到
`WAIT_STOP_CODE(SIGSTOP)`；`kill(pid, 18)` 后 `WCONTINUED` 收到
`WAIT_CONTINUED_CODE`，子进程再打印 handler，确认脱离 STOPPED。随后再次
`SIGSTOP`，确认仍为 STOPPED 后直接 `kill(pid, 9)`，`wait` 得到
`0x80000009`。本轮用无盘启动验收，`/sigtest`、`/pipetest`、`/suspendtest`、
`/sigwaittest`、`/restarttest`、`/altstacktest` 各自单轮回归不变。

F003.15 的进程组/会话用独立 `/pgrptest` 验收，另起一轮 QEMU：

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

A 先 `setpgid(0,0)` 自建组并写同步字节，C 再 `setsid()` 开新会话，B
`setpgid(0,A_pid)` 加入 A 组。父进程校验 A/B 的组为 A、会话为 1，C 的
`pgid/sid` 都为 C，C 作为会话组长调 `setpgid` 返回 -1。`kill(-A,19)` 后
A/B 的 PSTATE 都为 6、C 仍运行；`kill(-A,18)` 恢复。`kill(-C,9)` 因跨会话
返回 -1；`kill(-A,9)` 后 `wait` A/B 都是 `0x80000009`，最后单独杀 C。
`/stopconttest` 和其余六个测试在本内核上回归通过。

F003.16 的输入重定向不需要新测试程序，直接用无盘 shell 验收：

```text
fortuna> sink < /README
This image has no block device yet.
Files live in kernel .rodata via ramfs.
redirect: fd0 <- /README
fortuna> sink < /missing
redirect: not readable: /missing
```

第一条把 `/README` 的 76 B 通过 fd0 送进 `sink`，读到 EOF 后恢复终端；
第二条在 `open` 阶段失败，不执行 `sink`。`sink` 使用 `SYS_FD_READ(0)`，
因此能验证重定向本身；`cat` 自己按路径打开文件，不能用 `cat < /README` 验收。

## shell 命令

| 命令 | 作用 |
| --- | --- |
| `help` | 列出命令 |
| `echo ...` | 原样打印参数 |
| `uptime` | 打印 10 ms tick 和整秒 |
| `ps` | 列出 `PID TID PRI TSTATE PSTATE BLK`、进程/线程状态和阻塞计数 |
| `pid` | 打印当前进程 PID |
| `fork` | 复制当前进程，父进程阻塞 `wait`，打印子 PID、退出码和栈隔离结果 |
| `spawn` | 复制一个分段 `SYS_SLEEP(1200)` 的子进程，子进程自建进程组并登记到 4 槽作业表，打印 `spawn: pid N job M` 后返回 |
| `jobs` | 轮询作业表，打印 `<job> pid <pid> running` 或 `<job> stopped`；回收已退出作业，无作业打印 `jobs: none` |
| `fg <job>` | 把作业组切到前台，停止的作业先 SIGCONT，等退出或再次停止后收回终端，打印 `fg: done` 或 `fg: stopped` |
| `bg <job>` | 恢复停止的作业，打印 `bg: resumed`；running 作业打印 `bg: running` |
| `kill <pid> [sig]` | 给直接子进程或自己发信号，默认 15；18 恢复 STOPPED，19 冻结，`sig=0` 只探活 |
| `wait <pid>` | 回收 ZOMBIE 子进程，打印退出码；高位置 1 时附 `sig N`。shell 内建 `wait` 只等退出，不带 WUNTRACED/WCONTINUED |
| `sig` | 打印当前 pending 位图和 last signal |
| `ppid [pid]` | 打印指定 PID（默认自己）的父 PID；无父显示 0 |
| `orphan [child-sig]` | fork 子进程和孙进程，验证父进程退出后的孤儿收养；可指定终止子进程的信号 |
| `exec <path>` | 用 `FEXE` 镜像替换当前进程；`exec /sigtest` 运行信号 handler 与 pending 查询测试，`exec /pipetest` 运行 SIGPIPE 测试，`exec /suspendtest` 运行 SIGSUSPEND 测试，`exec /sigwaittest` 运行 SIGWAIT 测试，`exec /restarttest` 运行 EINTR/SA_RESTART 测试，`exec /altstacktest` 运行备用信号栈测试，`exec /stopconttest` 运行 SIGSTOP/SIGCONT 与 wait 停止/继续事件测试，`exec /pgrptest` 运行进程组/会话测试，`exec /unlinktest` 运行删除、目录项压缩和重建测试，`exec /renametest` 运行重命名、目标冲突和持久化测试，`exec /jobctltest` 运行控制终端、前台组和后台 SIGTTOU 测试，`exec /ttictest` 运行后台读写和 TSTP 停止测试 |
| `sink` | 把 fd0 读到 EOF，逐块写到 fd1 |
| `a \| sink` | 创建匿名管道，左命令 stdout 接到右命令 stdin；右侧必须是 `sink` |
| `cmd > path` | 把 stdout `dup2` 到已有可写文件，执行后恢复 |
| `cmd < path` | 把已有可读文件 `dup2` 到 stdin，执行后恢复终端 |
| `ls` | 列出 ramfs 和已挂载磁盘文件 |
| `cat <path>` | `open → read → close`，分块打印文件 |
| `write <path> [@offset] <text>` | `open → seek → write → close`，覆盖已有磁盘文件的字节 |
| `touch <path>` | 创建空磁盘文件，只支持 `/disk/<name>` |
| `append <path> <text>` | 从文件末尾追加文本，必要时分配块 |
| `truncate <path> <size>` | 把磁盘文件缩短到指定大小 |
| `cache` | 打印块缓存命中、缺失、写穿计数和存活 pipe 数 |
| `exec <path>` | 用 `FEXE` 镜像替换当前 shell，例如 `exec /exec` |
| `clear` | 发送 ANSI 清屏 |

终端支持退格和 Ctrl-C：退格删除当前字符，Ctrl-C 丢弃当前编辑行并回到提示符。
输入行进入 4 行队列；`SYS_READ` 阻塞等待，队列空时每 10 ms 轮询一次。
`ls` 的 ramfs 文件是 `/motd`、`/README`、`/hello.txt`、`/exec`、`/sigtest`、
`/pipetest`、`/suspendtest`、`/sigwaittest`、`/restarttest`、`/altstacktest`、
`/stopconttest`、`/pgrptest`、`/unlinktest`、`/renametest`、`/jobctltest`、
`/faulttest`、`/ttictest`；带盘时还列出
`/disk/hello.txt`、`/disk/long.txt`、`/disk/README`、`/disk/scratch.txt`；
`touch` 成功后会多出对应 `/disk/<name>`。`cat` 每次 `SYS_FD_READ` 读 128 字节，
由 fd 的 offset 推进，所以多块文件也能完整输出。`write` 先 `SYS_FD_SEEK` 再
`SYS_FD_WRITE`，只允许覆盖已有文件大小内的字节；`append` 仍用
`SYS_VFS_APPEND` 扩展，`truncate` 仍用 `SYS_VFS_TRUNCATE` 收缩。

`exec /exec` 会跳到第二个 U-mode 程序；它打印

```text
exec: U-mode program from ramfs
```

然后调用 `SYS_EXIT`，之后只剩 idle，不会回到 shell。`exec /nope` 和
`exec /motd` 会打印 `exec: failed: ...`，因为路径不存在或缺少 `FEXE` 头。

`make run` 会一直运行，用 `Ctrl-A X` 或外部 `timeout` 退出。

## host 单测

```bash
make test
```

预期输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
fortuna vfs tests: OK
```

Windows 下用 WSL：

```powershell
wsl -d kali-linux -- bash -lc 'cd /mnt/d/Aevum/src/kernel/fortuna && make test'
```

`build/` 是本地产物，已由 `.gitignore` 挡掉。不要直接 `make clean`：它会删除
整个 `build`，包括 `qemu_feed.py` 和已有的 QEMU 输入文件；只清构建产物时
手动删目标文件。

## 边界

- 只有 QEMU `virt` 这一条验收路径，没有实体 RV32 板。
- `SYS_EXEC` 只支持 `FEXE` + 平铺 RV32 镜像，不是 ELF 加载器；没有参数和环境。
- 成功 exec 会替换 shell；第二个程序退出后没有 shell 重新拉起。
- 常驻用户进程只有 shell 一个；`fork` 子进程会立即退出并被 `wait` 回收，
  没有多线程进程和 COW。父进程先退出时直接子进程 reparent 到 PID 1，
  F003.15 起组和会话存在；F003.21 增加 PID 1 控制会话和同会话前台组查询/
  设置，F003.25 增加后台 TTY 读写拦截和 `SIGTSTP`/`SIGTTIN`/`SIGTTOU`
  默认停止；F003.27 增加 4 槽 shell 作业表和 `jobs/fg/bg`。`spawn` 之外的
  `fork`/管道子进程不登记作业，前台作业仍靠 `kill` 停下，没有 Ctrl-Z 行规程。
- F003.3 有 pending 位图和默认动作；F003.5 增加最小用户 handler
  （`sigaction/sigreturn`），F003.6 增加 `SIG_IGN` 和每进程 `sig_blocked`
  位图（`SYS_SIGPROCMASK`），F003.8 增加 `SYS_SIGSUSPEND` 的原子等信号和
  旧掩码恢复，F003.9 增加 `SYS_SIGPENDING` 的 blocked pending 查询，
  F003.10 增加 `SYS_SIGWAIT` 的等待和原子取走，F003.11 让 `SIG_IGN` 在发送
  时丢弃并清理同号 pending，F003.12 增加 `EINTR(-3)`、`SYS_SIGACTION_FLAGS`
  和 `SA_RESTART`，F003.13 增加 `SYS_SIGALTSTACK` 和 `SA_ONSTACK`，F003.14
  增加 `SIGSTOP/SIGCONT` 和 STOPPED，F003.15 增加 `pgid/sid`、
  `getpgid/setpgid/getsid/setsid` 和组信号；F003.21 增加控制会话和前台组；
  F003.25 增加 `SIGTSTP`/`SIGTTIN`/`SIGTTOU` 默认停止和 TTY 前后台 I/O
  拦截；F003.27 补上 shell 作业表和 `jobs/fg/bg`，`SYS_WAIT` 可返回
  stop/continue 事件。
  `SIGKILL/SIGSTOP` 不能注册 handler，也不能真正屏蔽；`SIGKILL` 永远默认终止。
  `SIGCONT` 可注册 handler，默认忽略。单进程 `kill` 只允许自己或直接子进程；
  组信号放宽到同会话，`kill(0,sig)` 发当前组、`kill(-pgid,sig)` 发指定组，
  但没有 `kill(-1,sig)` 全部进程语义；信号只在返回 U-mode 时投递。
  `SIGSUSPEND` 和 `SIGWAIT` 都用 1 tick 轮询，不是信号等待队列。
- `SYS_READ` 用 10 ms 轮询实现阻塞，不是等待队列；pipe 读写也用同样的轮询。
- 管道只有 4 个、每个 64 B，fd 表 8 槽；`|` 只支持一段且右侧固定 `sink`，
  没有 `pipe2`、多段管道和并发命令组；向无读端 pipe 写会收到 `SIGPIPE`，
  默认终止，忽略或屏蔽时返回 `EPIPE(-32)`。
- 备用信号栈没有独立页，必须落在唯一可写的用户栈页
  `0x81006000..0x81007000` 内，至少 256 B、16 B 对齐；handler 运行期间不能
  修改，未配置时带 `SA_ONSTACK` 的 handler 回退普通栈。
- STOPPED 不保存冻结前的 READY/BLOCKED 原因，SIGCONT 后按 READY 重新竞争；
  单进程冻结只作用于一个绑定线程；F003.15 的组 STOP 会遍历组内成员。
  F003.21 已有控制终端和前台组；F003.25 已补 `SIGTSTP/SIGTTIN/SIGTTOU` 和
  TTY 前后台读写拦截；F003.27 已补 shell 4 槽 `jobs/fg/bg` 作业表和
  `tcsetpgrp` 后台检查。仍未做 Ctrl-Z 行规程、孤儿组规则和 stopped 作业
  超时清理；wait 只有单 stop/continue 标志，不是事件队列。
- 重定向支持 `cmd > path`、`cmd < path` 和 `cmd >> path`：输出目标必须是已有
  可写文件，`>` 不 truncate，`>>` 从 EOF 追加；输入目标必须是已有可读文件；
  没有引号、转义和重定向组合。
  shell `.user` 已到 19,040 B，五页 20 KiB 余 1,440 B；仍不建议无核算地
  堆命令文案。
- VFS 是平铺名字表，22 个静态节点；没有目录对象、权限和动态挂载。
- FortunaFS 支持创建空文件、追加/扩展、收缩、删除和同层重命名普通文件；
  16 个固定 inode、单块根目录（最多 16 项）、4 个直接块指针，单文件最大
  2 KiB；没有间接块、块位图和 fsck。不能创建嵌套目录；重命名不能跨目录或
  覆盖目标；块分配靠扫描所有 inode，创建/追加/删除/重命名的元数据写入没有
  事务，失败可能留下孤儿 inode 或未计入 size 的数据。删除只压缩目录项并清零
  inode，不回收根目录 inode，也不检查打开 fd；重命名不改 inode，旧 fd 继续
  指向同一节点。`truncate` 不清零被释放块；VFS 节点满时创建会在写盘前被拒绝。
  `VFS_NAME_MAX=24` 限制路径：`/disk/<name>` 最多 24 个字符，
  带前导斜杠时 name 最多 18 个字符。
- 块缓存 8 槽、写穿、轮询块设备；没有 dirty 回写、预读和并发一致性。
- virtio-blk 只做单扇区读/写和轮询完成，没有批量请求和分区扫描。
- 每线程内核栈固定 4 KiB；用户地址空间固定五页代码、一页 guard 和一页栈，
  没有按需分页、COW 和用户堆增长。U-mode 页错误投递 `SIGSEGV`，不补页。
- 没有优先级继承和硬实时最坏延迟统计。
