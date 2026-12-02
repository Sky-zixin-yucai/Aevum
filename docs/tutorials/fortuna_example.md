# Fortuna 示例

当前最小端到端示例是 P2.2.2 的 U-mode shell、`exec`，P4.3/P4.4 的
FortunaFS 挂载、覆盖写、创建、追加/截断和写穿块缓存，P5.0 的 fd
`open/read/write/close`，F002.1 的每进程 fd 和 PID 1，F002.2 的进程
状态跟随和 `ps` 的 `PSTATE/BLK` 观测，F003.1 的每进程页表、
`fork`/`wait` 和子进程回收，F003.2 的匿名 pipe、`dup2` 管道与重定向，
以及 F003.3 的 pending 信号、`kill` 默认终止和 `spawn/kill/wait/sig`，
F003.4 的孤儿 reparent 和 `ppid/orphan`，F003.5 的最小用户信号 handler，
F003.6 的信号屏蔽字和 `SIG_IGN`，F003.7 的无读端 pipe `SIGPIPE`，F003.8 的
`SIGSUSPEND`，F003.9 的 `SIGPENDING`，F003.10 的 `SIGWAIT`，F003.11 的
`SIG_IGN` 生成期丢弃，F003.12 的 `EINTR` 与 `SA_RESTART`，F003.13 的
备用信号栈与 `SA_ONSTACK`，F003.14 的 `SIGSTOP/SIGCONT` 与 STOPPED，
F003.15 的进程组/会话与组信号，F003.16 的 stdin 文件重定向，F003.17 的
无读端 `EPIPE(-32)`，F003.18 的 `>>` 追加重定向和 `FD_APPEND`，F003.19 的
FortunaFS 普通文件删除和 `SYS_VFS_REMOVE`，F003.20 的同层重命名和
`SYS_VFS_RENAME`，F003.21 的控制终端会话和前台进程组，以及 F003.25 的
后台 TTY 读写拦截和 `SIGTSTP/SIGTTIN/SIGTTOU` 默认停止：

```bash
cd src/kernel/fortuna
make
make disk
make run-disk
```

预期输出开头：

```text
Fortuna S-mode boot
virtio-blk: base 0x10008000 v1 sectors 2048
fortunafs: mounted /disk, files 4
shell ready
Fortuna user shell (U-mode)
fortuna>
```

`files 4` 是 `make disk` 干净镜像；P4.4 `touch` 后会增长。

`v1` 是 QEMU 默认 legacy MMIO；`-global virtio-mmio.force-legacy=false`
会打印 `v2`。两种路径都能挂载同一个 FFS1 镜像。

shell 在 `0x81000000` 的 U-mode 运行。它把 `a0..a3` 参数和 `a7` 调用号
放好后执行 `ecall`；`trap_handler()` 识别 `scause=8`，`sepc += 4`，
`syscall_dispatch()` 校验用户指针再分派。

可以试：

```text
fortuna> help
fortuna> echo hi
hi
fortuna> ls
/motd  34 bytes
/README  76 bytes
/hello.txt  17 bytes
/exec  71 bytes
/disk/hello.txt  991 bytes
/disk/long.txt  1520 bytes
/disk/README  480 bytes
/disk/scratch.txt  128 bytes
fortuna> cat /motd
Fortuna RV32
P2.2 read-only ramfs
fortuna> cat /disk/hello.txt
Fortuna persistent hello
This file is read from virtio-blk.
It is not embedded in kernel .rodata.
The filesystem maps it through inode 2.
...
fortuna> ps
PID TID PRI TSTATE PSTATE BLK
0 0 0 READY UNUSED 0
1 1 7 RUNNING RUNNING 47
fortuna> uptime
ticks 250 (2 s)
fortuna> fork
parent: forked 2
child: pid 2
parent: wait pid 2 code 7 stack isolated
fortuna> cat /README | sink
This image has no block device yet.
Files live in kernel .rodata via ramfs.
pipe: pid 3 code 0
fortuna> cache
cache hits 4 misses 3 writes 0 pipes 0
fortuna> spawn
spawn: pid 4 job 1
fortuna> ps
PID TID PRI TSTATE PSTATE BLK
0 0 0 READY UNUSED 0
1 1 7 RUNNING RUNNING <n>
4 4 7 BLOCKED BLOCKED 1
fortuna> kill 4 15
kill: pid 4 sig 15
fortuna> wait 4
wait: pid 4 code 2147483663 sig 15
fortuna> sig
sig: pending 0 last 17
fortuna> cat /README > /disk/hello.txt
redirect: fd1 -> /disk/hello.txt
fortuna> echo BACK
BACK
fortuna> sink < /README
This image has no block device yet.
Files live in kernel .rodata via ramfs.
redirect: fd0 <- /README
fortuna> echo APPEND-MARK >> /disk/hello.txt
redirect: fd1 >> /disk/hello.txt
fortuna> cat /disk/hello.txt
...
APPEND-MARK
fortuna> echo BACK
BACK
fortuna> nosuch
sh: nosuch: not found
fortuna> exec /exec
exec: U-mode program from ramfs
```

`cat /disk/hello.txt` 走 `SYS_OPEN → SYS_FD_READ → SYS_CLOSE`，每次读 128
字节，由 fd 的 offset 推进，所以 991 B（2 块）能完整输出；`cat
/disk/long.txt` 的 1520 B（3 块）同理。`cat /motd` 仍来自 ramfs。
`sink < /README` 由 shell 保存 fd0、打开只读 `/README` 并 `dup2` 到 fd0，
`sink` 读到 EOF 后 shell 恢复终端，所以下一条 `echo` 仍从键盘读。
`echo APPEND-MARK >> /disk/hello.txt` 用 `FD_WRONLY|FD_APPEND` 打开文件，
`dup2` 到 fd1，`fd_write` 走 `vfs_append_node`，文件从 991 B 增到 1,005 B，
原内容保留，末尾多出 `APPEND-MARK`。

`exec /unlinktest` 用 `SYS_VFS_REMOVE` 删除 `/disk` 下的普通文件：先创建
`unlink_a.txt` 和 `unlink_b.txt`，各写 4 B；删掉 A 后 A 不可再打开，B 仍能读
到 `BBBB`，说明后续 32 B 目录项已前移；再删 B。随后对 `unlink.txt` 做创建、
删除、同名重建和再删除。输出：

```text
fortuna> exec /unlinktest
unlinktest: start
unlinktest: pair PASS
unlinktest: remove PASS
unlinktest: finish PASS
```

删除后 `ls` 不再列出三个临时文件，重启后也不存在；`remove("/disk")`、
`remove("/README")` 和不存在路径都被拒绝。删除只清零目标 inode，根目录
inode 保留，数据块由后续分配扫描释放。

`exec /renametest` 用 `SYS_VFS_RENAME` 在同层改名：把 `rename_a.txt` 的
`AAAA` 改成 `rename_b.txt`，旧名不可打开、新名仍可读，追加 `BB` 后内容为
`AAAABB`；同名调用成功，目标已存在时拒绝且源文件不变；最后把 `KEEP` 改成
`rename_final.txt` 留在盘上。输出：

```text
fortuna> exec /renametest
renametest: start
renametest: pair PASS
renametest: persist PASS
renametest: finish PASS
```

重启后 `ls` 为 5 个磁盘文件，`cat /disk/rename_final.txt` 仍是 `KEEP`。改名
只改 32 B 目录项名称和 VFS 节点名，inode、数据块、根目录大小不变，也不额外
占用 VFS 槽；目标已存在、目录、ramfs 文件、不存在源和嵌套路径都返回 -1。

`exec /jobctltest` 用 F003.21 的 `SYS_TCGETPGRP(51)`/`SYS_TCSETPGRP(52)`
验证控制终端：先确认 fd0/fd2 的前台组等于 shell 的 `pgid`，再检查 pipe fd、
越界 fd、`pgid=0` 和 9999 都失败。随后 fork 子进程 A 自建组，父进程把前台
组切到 A，A 收到 pipe 放行后查询到自己的组，父进程再切回；最后 fork 子进程
B `setsid()`，B 的查询/设置和父进程的跨会话设置都失败。带盘和无盘输出相同：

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

控制终端固定为 PID 1 的会话；`setsid` 后的新会话失去 console，查询和设置
返回 -1。F003.25 已补后台读写拦截和 `SIGTTIN/SIGTTOU/SIGTSTP`，F003.27 给
`tcsetpgrp` 加了后台 `SIGTTOU` 检查，并给 shell 加了 4 槽 `jobs/fg/bg`
作业表。SIGTTOU 默认时后台 `tcsetpgrp` 停住调用者；屏蔽 TTOU 后允许切换。
但没有 Ctrl-Z 行规程，作业也不能保存命令行。

`fork` 复制当前 shell 的五页代码、一页栈和 fd 表，子进程从同一个 `ecall` 后
返回 0，父进程拿到子 PID。父进程随后阻塞在 `SYS_WAIT`；子进程打印 PID 并以
7 退出，父进程回收后打印 `code 7`。`stack isolated` 说明父子栈页是深拷贝：
父进程的 guard 仍是 `0x1234`，子进程改写的是自己的副本。`ps` 在回收后只剩
idle 和 shell，说明线程槽、页表和 PCB 都已释放。

`cat /README | sink` 创建匿名 pipe 并 `fork`：子进程把 pipe 写端 `dup2` 到
fd1 后执行 `cat`，父进程把读端 `dup2` 到 fd0 后执行 `sink`，读到 EOF 后
`wait` 子进程。`/README` 有 76 B，超过 64 B pipe 容量，所以也验证了写满
阻塞。`cat /README > /disk/hello.txt` 保存 stdout、打开已有可写文件、
`dup2` 到 fd1，命令结束后恢复 stdout；`echo BACK` 仍输出到终端，说明恢复
成功。`cache` 的 `pipes 0` 说明管道对象已回收。

`spawn` 的子进程调用 `SYS_SLEEP(1200)`，`ps` 显示 BLOCKED；`kill 4 15`
只允许父进程给自己的直接子进程发信号，子进程被唤醒后在返回 U-mode 前看到
pending SIGTERM，按默认动作退出，退出码 `0x8000000f`。`wait` 打印
`code 2147483663 sig 15`，`sig` 的 `pending 0` 说明 SIGCHLD 已被回收清除，
`last 17` 是刚处理的 SIGCHLD。

孤儿收养：

```text
fortuna> orphan
orphan: child 2 forked 3
orphan: child 2 code 0
orphan: adopted 3 ppid 1
orphan: adopted 3 code 2147483650 sig 2
fortuna> ppid 1
ppid: pid 1 ppid 0
```

`orphan` 的子进程 fork 出孙进程后正常退出，孙进程被 PID 1 收养；shell
按 `ppid==1` 找到它，发 SIGINT 并 `wait`，得到 `0x80000002`。
`orphan 15` 把子进程的 `exit(0)` 换成 SIGTERM 终止，孙进程仍被收养，
说明正常退出和信号终止两条路径都调用了 `process_reparent_orphans()`。

用户信号 handler、屏蔽字和 `SIG_IGN`：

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

`sigtest` 先用 SIGTERM 验证 `SIG_IGN` 不终止；再注册 SIGINT handler 并用
`SIG_BLOCK` 屏蔽，`kill(self, SIGINT)` 只置 pending，`SIG_UNBLOCK` 后回到
U-mode 才进入 handler。其中 `pending PASS` 来自 F003.9 的 `SIGPENDING`：
空指针返回 -1，栈上指针读回 `pending & sig_blocked` 的 SIGINT 位。最后才是
SIGINT handler 内再次 `kill` 的延迟投递，
以及 SIGCHLD handler：`fork` 子进程并 `sleep`，子进程退出后投递，`wait`
回收并确认 `pending 0`。`/sigtest` 是独立 `FEXE` 镜像，链接在
`0x81000004`，不占 shell 的 16 KiB 用户代码预算。

无读端 pipe 的 `SIGPIPE`（另起一轮启动，因为 `exec` 会替换 shell）：

```text
fortuna> exec /pipetest
pipetest: ignore EPIPE
pipetest: default
```

父进程把 `SIGPIPE` 设为 `SIG_IGN`，再屏蔽 SIGPIPE 后关闭 pipe 读端并写，
`SYS_FD_WRITE` 返回 `EPIPE(-32)`，blocked pending 也立即为 0；解除屏蔽后仍为
0。再 `fork` 子进程，子进程把 `SIGPIPE` 设为 `SIG_DFL` 后写，父进程 `wait`
得到 `0x8000000d`（`sig 13`）。`/pipetest` 也是独立 `FEXE` 镜像，避免 `sigtest`
超过 4092 B 正文上限。

`sigsuspend`（另起一轮启动）：

```text
fortuna> exec /suspendtest
suspendtest: PASS
```

父进程 `fork` 后睡 20 tick，再给子进程发 SIGTERM 和 SIGINT；子进程把
SIGTERM 设为 `SIG_IGN`、屏蔽 SIGTERM 后调用 `user_sigsuspend(0)`。SIGTERM
不进入 pending、不结束等待；SIGINT handler 运行后 `SIGSUSPEND` 返回 -1，
子进程确认 pending 0、`last SIGINT` 和旧掩码恢复，父进程 `wait` 到 0 才
打印 PASS。

`sigwait`（另起一轮启动）：

```text
fortuna> exec /sigwaittest
sigwaittest: wait PASS
sigwaittest: take PASS
sigwaittest: mask PASS
sigwaittest: PASS
```

父进程 `fork` 后睡 20 tick，再发 SIGINT。子进程先拒绝空集合、未屏蔽集合
和空输出指针；把 SIGINT 屏蔽后拒绝坏栈指针，再在 `sigwait` 中阻塞等待
父进程的信号。取到后 pending 清零、`last SIGINT`，handler 不运行。第二段
给自己发 SIGINT，验证已有 pending 的立即取走；最后读回屏蔽字不变，父进程
`wait` 到 0 才打印 PASS。`SIGWAIT` 只取 `pending & set` 的最低信号位，不改变
屏蔽字，也不跑 handler。

EINTR 与 `SA_RESTART`（另起一轮启动）：

```text
fortuna> exec /restarttest
restarttest: start
restarttest: handler
restarttest: EINTR PASS
restarttest: handler
restarttest: SA_RESTART PASS
restarttest: PASS
```

父进程在 pipe read 上阻塞；子进程睡 5 tick 后关闭写端并退出，内核向父进程
投递 `SIGCHLD`。flags=0 时第一次 read 返回 `-3`、handler 运行一次，第二次
read 读到 EOF；`SA_RESTART` 时同一个 read 在 handler 返回后自动重执行并读到
EOF。每段只打印一次 handler，说明信号帧没有重复投递。

备用信号栈（另起一轮启动）：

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

程序配置 `0x81006000 + 0x800` 的备用栈，把 SIGINT handler 注册为
`SA_ONSTACK`。handler 根据 148 B 信号帧地址判断自己是否在备用栈内，并把
`sigreturn` 恢复的 `a0` 写成不同标记；关闭备用栈后再发一次 SIGINT，handler
退回普通栈。`oldp` 回写也验证了旧区间。

冻结与恢复（另起一轮启动）：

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

父进程等子进程装好 SIGCONT handler 后发 `SIGSTOP(19)`，子进程进入 STOPPED；
测试按 `ps` 同一来源的 PSTATE 读为 6。`SIGCONT(18)` 让子进程重新竞争 CPU，
handler 打印后继续 sleep。再次 `SIGSTOP` 后直接 `SIGKILL(9)`，内核先解冻再
终止，`wait` 得到 `0x80000009`。

进程组/会话（另起一轮启动）：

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

A 用 `setpgid(0,0)` 自建组，C 用 `setsid()` 开新会话，B 用
`setpgid(0,A_pid)` 加入 A 组。父进程确认 A/B 的组是 A、会话是 1，C 的
`pgid/sid` 都是 C，C 作为会话组长调 `setpgid` 得到 -1。`kill(-A,19)` 后
A/B 都是 PSTATE 6、C 不受影响；`kill(-A,18)` 恢复。`kill(-C,9)` 跨会话
被拒；`kill(-A,9)` 后 A/B 都以 `0x80000009` 退出。

覆盖写：

```text
fortuna> write /disk/scratch.txt P4.3 persistent write
write: 21 bytes
fortuna> cat /disk/scratch.txt
P4.3 persistent write
fortuna> cache
cache hits 9 misses 4 writes 1 pipes 0
fortuna> write /disk/long.txt @500 P4.3 cross-block write boundary test
write: 36 bytes
fortuna> cache
cache hits ... misses ... writes 3 pipes 0
```

`write` 先 `SYS_OPEN` 打开写 fd，再按 `@offset` 调 `SYS_FD_SEEK`，最后
`SYS_FD_WRITE` 并 `SYS_CLOSE`；只改已有文件大小内的字节，`@offset` 可以跨
512 B 块。每次写都先 `block_write()` 写穿设备，再更新缓存。退出 QEMU 后
不重新生成镜像，第二次启动 `cat /disk/scratch.txt` 仍能看到上次写的内容。

创建、追加和截断：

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

`touch` 写空 inode、根目录项和 root inode size；`append` 缺块时扫描所有
inode 的直接块引用找空闲块，写数据后再写 inode；`truncate` 只收缩，清掉
超出新 size 的 direct 引用，不清零被释放块。退出 QEMU 后不重做镜像，第二次
启动的输出从 `fortunafs: mounted /disk, files 4` 变成 `files 5`，
`cat /disk/demo.txt` 仍是 `hel`。单文件最大 2048 B，追加超过上限返回失败。

`exec /exec` 先把 `/exec` 的 `FEXE` 正文复制到 `0x81000004`，把代码页从
U|RW 切回 U|RX，执行 `sfence.vma` 和 `fence.i`，然后清零 trap frame 并
`sret` 到第二个程序。成功后 shell 已被替换，第二个程序调用 `SYS_EXIT`，
之后只剩 idle。`exec /nope` 和 `exec /motd` 会返回 -1，shell 打印
`exec: failed: ...`，不会跳到错误地址。

`SYS_READ` 阻塞等待终端行；没有输入时 shell 线程 BLOCKED，idle 运行。
`ps` 显示 idle 和用户 shell；终端支持退格；Ctrl-C 丢弃当前编辑行并回到提示符。

启动路径：OpenSBI → `arch/riscv/start.S` → `main.c` → `vm.c` → `sched.c` →
`trap.S` → `trap.c` / `syscall.c` / `drivers/uart.c` / `drivers/plic.c` /
`drivers/virtio_blk.c` → `tty.c` / `vfs.c` / `ramfs.c` / `fortunafs.c` →
`user/shell.c` →（可选）`user/exec.c`。

F001/F002.1/F002.2 和 P5.0 的 host 单测仍然保留：

```bash
make test
```

输出：

```text
fortuna process tests: OK
fortuna fd tests: OK
fortuna vfs tests: OK
```

`SYS_EXEC` 只支持 `FEXE` 平铺镜像；FortunaFS 已支持覆盖写、创建、追加/扩展、
收缩、删除和同层重命名普通文件，但仍没有嵌套目录、块位图、fsck、根目录
inode 回收和事务回滚；fd 已按进程隔离，shell 是 PID 1，进程状态跟随线程，`ps`
显示 `PSTATE` 和 `BLK`。
F003.1 已有每进程页表、`fork`/`wait`、子进程回收和内核 trap 栈；F003.2 已有
4 个 64 B pipe、`dup2`、一段管道和 `>`/`<` 重定向；F003.3 已有 pending 位图、
`kill` 默认终止和 SIGCHLD；F003.4 已有父进程退出后的直接子进程 reparent 到
PID 1；F003.5 已有最小用户 handler、`SIGACTION/SIGRETURN` 和 `/sigtest`；
F003.6 已有 `sig_blocked`、`SIG_IGN` 和 `SIGPROCMASK`，F003.7 已有无读端
pipe 的 `SIGPIPE`，F003.8 已有 `SIGSUSPEND` 的原子等信号和旧掩码恢复，
F003.9 已有 `SIGPENDING` 的 blocked pending 查询，F003.10 已有 `SIGWAIT`
的阻塞等待和原子取走，F003.11 让 `SIG_IGN` 在生成时丢弃，F003.12 已有
`EINTR(-3)` 和逐信号 `SA_RESTART`，F003.13 已有备用信号栈和 `SA_ONSTACK`，
F003.14 已有 `SIGSTOP/SIGCONT` 和 STOPPED，F003.15 已有 `pgid/sid`、
`getpgid/setpgid/getsid/setsid` 和同会话组信号，F003.16 已有 `cmd < path`
的 fd0 文件重定向，F003.17 已有无读端 `EPIPE(-32)`，F003.18 已有
`cmd >> path` 和 `FD_APPEND`，F003.19 已有 `SYS_VFS_REMOVE` 的普通文件
删除、目录项压缩和同名重建，F003.20 已有 `SYS_VFS_RENAME` 的同层重命名、
目标冲突拒绝和重启持久化，F003.21 已有控制终端会话和前台组查询/设置。但
`fork` 是深拷贝而不是
COW，常驻用户进程仍只有 shell，子进程立即退出；信号没有嵌套 handler，
F003.25 已有 `SIGTTIN/SIGTTOU/SIGTSTP` 默认停止和 TTY 前后台读写拦截，
F003.27 已有 4 槽 shell 作业表和 `jobs/fg/bg`，但没有 Ctrl-Z 行规程和完整
POSIX 作业控制；STOPPED 只冻结单个绑定线程，备用栈也只能落在现有用户栈页内；
管道已返回 `EPIPE`，但右侧固定 `sink`，没有多段管道和完整
POSIX 文件语义。
