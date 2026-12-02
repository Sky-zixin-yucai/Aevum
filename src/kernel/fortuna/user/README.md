# user

当前有十五个 U-mode 程序和一个 header-only 用户库：

- `lib.h`：`syscall3/syscall4`、`user_write/user_puts/user_read/user_exit/user_exec/
  user_vfs_write/user_block_stat`，以及 fd/pipe/PID/fork/wait/signal/sleep/ppid
  /sigaction/sigaction_flags/sigaltstack/sigreturn/sigprocmask/sigsuspend/sigpending/sigwait
  /getpgid/setpgid/getsid/setsid/tcgetpgrp/tcsetpgrp/vfs_remove/vfs_rename
  包装，不链接 libc。
- `shell.c`：交互 shell，链接 `0x81000000`，代码五页，栈
  `0x81006000..0x81006fff`，代码和栈之间的 `0x81005000..0x81005fff` 是 guard。
- `exec.c`：第二个程序，链接 `0x81000004`，由 `SYS_EXEC` 从 ramfs 装入。
- `sigtest.c`：F003.5/F003.6/F003.9 的独立信号测试程序，链接 `0x81000004`，
  注册为 `/sigtest`；覆盖 `SIG_IGN`、block/unblock、SIGINT handler 内延迟
  投递、`sigreturn`、blocked pending 查询和 SIGCHLD handler。
- `pipetest.c`：F003.7 的独立 `SIGPIPE` 测试程序，链接 `0x81000004`，注册为
  `/pipetest`；父进程验证 `SIG_IGN` 下无读端写返回 `EPIPE(-32)`，且 F003.11 后
  屏蔽 SIGPIPE 时 blocked pending 仍为 0，子进程验证 `SIG_DFL` 下退出码
  `0x8000000d`。
- `suspendtest.c`：F003.8 的独立 `SIGSUSPEND` 测试程序，链接 `0x81000004`，
  注册为 `/suspendtest`；父进程给子进程发 SIGTERM/SIGINT，子进程验证
  `SIG_IGN` 不打断等待、SIGINT handler 运行、pending 清空和旧掩码恢复。
- `sigwaittest.c`：F003.10 的独立 `SIGWAIT` 测试程序，链接 `0x81000004`，
  注册为 `/sigwaittest`；父进程延迟发 SIGINT，子进程验证阻塞等待、原子
  取走、pending/`last_sig`、handler 不运行和屏蔽字不变。
- `restarttest.c`：F003.12 的独立 `EINTR/SA_RESTART` 测试程序，链接
  `0x81000004`，注册为 `/restarttest`；用 SIGCHLD 打断父进程的 pipe read，
  flags=0 验证返回 -3 后第二次读 EOF，`SA_RESTART` 验证同一个 read 自动
  重启后读 EOF。
- `altstacktest.c`：F003.13 的独立备用信号栈测试程序，链接 `0x81000004`，
  注册为 `/altstacktest`；配置 `0x81006000 + 0x800` 备用栈，SIGINT handler
  带 `SA_ONSTACK`，通过信号帧地址验证备用栈；关闭备用栈后再发 SIGINT，
  验证退回普通栈。
- `stopconttest.c`：F003.14 的独立冻结/恢复测试程序，链接 `0x81000004`，
  注册为 `/stopconttest`；父进程等子进程装好 SIGCONT handler 后 SIGSTOP，
  按线程槽确认 PSTATE=6，再 SIGCONT 确认恢复和 handler 打印，最后再次
  SIGSTOP 后 SIGKILL，`wait` 验证 `0x80000009`。
- `pgrptest.c`：F003.15 的独立进程组/会话测试程序，链接 `0x81000004`，
  注册为 `/pgrptest`；A 自建组、C `setsid`、B 加入 A 组，父进程校验身份和
  会话组长限制，验证组 STOP/CONT、跨会话 `kill(-C)` 被拒、组 SIGKILL。
- `unlinktest.c`：F003.19 的独立删除测试程序，链接 `0x81000004`，注册为
  `/unlinktest`；创建两个文件删一留一验证目录项压缩，再对 `unlink.txt`
  做创建、删除、同名重建和再删除，并拒绝目录、ramfs 和不存在路径。
- `renametest.c`：F003.20 的独立重命名测试程序，链接 `0x81000004`，注册为
  `/renametest`；改名后验证旧名消失、新名内容/追加保持、目标冲突、同名
  no-op 和二次改名，最后留下 `rename_final.txt` 供重启后检查。
- `jobctltest.c`：F003.21 的独立控制终端测试程序，链接 `0x81000004`，注册为
  `/jobctltest`；验证 fd0/fd2 前台组、非法 fd/pgid、子组建组后切换、子会话
  和跨会话拒绝；F003.27 另加后台 `tcsetpgrp` 在 SIGTTOU 默认时停住、屏蔽时
  放行两条用例。
- `faulttest.c`：F003.23/F003.24 的独立页错误测试程序，链接 `0x81000004`，注册为
  `/faulttest`；三个子进程分别访问栈上方的 `0x81007000`、guard
  `0x81005000` 和再次访问 `0x81007000`：前两个走默认动作并验证 `wait`
  得到 `0x8000000b`，第三个注册 `SIGSEGV` handler 后 `exit(77)`。
- `ttictest.c`：F003.25 的独立作业控制测试程序，链接 `0x81000004`，注册为
  `/ttictest`；验证后台组读 fd0 收到 `SIGTTIN`、写 fd1 收到 `SIGTTOU`，
  以及 `SIGTSTP` 默认停止和 `SIGCONT` 后恢复。

`shell.c` 提示符 `fortuna> `，命令：
`help/echo/uptime/ps/pid/fork/spawn/jobs/fg/bg/kill/wait/sig/ppid/orphan/sink/ls/cat/write/cache/
touch/append/truncate/exec/clear`，并支持 `cat /README | sink`、`cat /README > /disk/hello.txt` 和
`sink < /README`。
`SYS_READ` 阻塞等待终端行；shell 输出走 fd1，因此可以被 `dup2` 重定向。
`< path` 把已有可读文件 `dup2` 到 fd0，命令结束后恢复终端 stdin。
`write` 用 fd `open/seek/write/close` 覆盖已有磁盘文件，`cache` 打印块缓存
计数和 `SYS_PIPE_COUNT` 的存活 pipe 数。

`spawn` 的 child 以 120 次 `SYS_SLEEP(10)` 分段睡约 1200 tick 后阻塞；F003.27
起 child 恢复 SIGTSTP/SIGTTIN/SIGTTOU 默认动作、`setpgid(0,0)` 自建组，父进程
登记到栈上 4 槽作业表并打印 `spawn: pid N job M`。
`kill <pid> [sig]` 默认 SIGTERM(15)，只允许给自己或直接子进程；
18 恢复 STOPPED，19 立即冻结；
`wait <pid>` 回收 ZOMBIE 并打印退出码，若高位置 1 再打印 `sig N`；
`sig` 打印当前 pending 位图和 last signal。SIGCHLD 会被 `wait` 清掉，
所以子进程回收后 `pending` 为 0，`last` 通常显示 17。

`jobs` 逐槽更新状态：进程消失或 ZOMBIE 就回收并释放槽，PSTATE=6 标
`stopped`，其余标 `running`；输出 `<job> pid <pid> running`、`<job> stopped`
或 `jobs: none`。`fg <job>` 切前台、对 stopped 作业向组发 SIGCONT，再用
`wait(WUNTRACED)` 等停止或退出，最后把终端切回 shell 组；`bg <job>` 只恢复
stopped 作业。作业表固定 4 槽，第 5 个并发作业报满；不保存命令行。

```text
fortuna> spawn
spawn: pid 2 job 1
fortuna> jobs
1 pid 2 running
fortuna> kill 2 19
1 stopped
fortuna> bg 1
bg: resumed
fortuna> fg 1
fg: done
fortuna> jobs
jobs: none
```

`ppid [pid]` 按线程槽扫描并打印父 PID；`orphan [child-sig]` 用匿名 pipe
同步父/子：child fork 出孙进程后正常退出，或按 `child-sig` 等待父进程
`kill`。父进程 `wait` child 后按 `ppid==1` 找到被收养的孙进程，打印 PID 和
ppid，再发 SIGINT 并 `wait`。`child-sig` 只接受 1..31，拒绝 0、19 和 32+。

`exec /sigtest` 运行信号测试：先确认 `SIGKILL`、信号 0 和 handler 外
`sigreturn` 都被拒绝；注册 `SIGTERM(SIG_IGN)` 并给自己发送，确认忽略；
再注册 SIGINT handler，`SIG_BLOCK` 屏蔽 SIGINT，`kill(self, SIGINT)` 后
handler 不运行、pending 只保留 SIGINT 位；`SIG_UNBLOCK` 后在返回 U-mode 时
进入 handler。随后才是 SIGINT handler 内再次发 SIGINT 的延迟投递，以及
SIGCHLD handler。正常输出：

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

`pending PASS` 是 F003.9 的 `user_sigpending(&set)` 检查：空指针返回 -1，
栈上 `u32` 读回屏蔽中的 SIGINT 位，查询本身不消费 pending。

F003.7 的 `SIGPIPE` 用独立 `/pipetest`：

```text
fortuna> exec /pipetest
pipetest: ignore EPIPE
pipetest: default
```

`pipetest` 的父进程把 `SIGPIPE` 设为 `SIG_IGN`，再屏蔽 SIGPIPE 后关闭 pipe
读端并写，确认返回 `EPIPE(-32)` 且 blocked pending 立即为 0；解除屏蔽后仍为
0。随后 `fork` 子进程，子进程关闭读端、把 `SIGPIPE` 设为 `SIG_DFL` 后写，
父进程 `wait` 得到 `0x8000000d`。

F003.8 的 `SIGSUSPEND` 用独立 `/suspendtest`：

```text
fortuna> exec /suspendtest
suspendtest: PASS
```

父进程 `fork` 后睡 20 tick，再给子进程发 SIGTERM 和 SIGINT；子进程把
SIGTERM 设为 `SIG_IGN`、屏蔽 SIGTERM 后 `user_sigsuspend(0)`。SIGTERM
不进入 pending、不结束等待；SIGINT handler 运行后返回 -1，子进程确认
pending 0、`last SIGINT` 和旧掩码里的 SIGTERM 位恢复，父进程 `wait` 到 0
才打印 PASS。

F003.10 的 `SIGWAIT` 用独立 `/sigwaittest`：

```text
fortuna> exec /sigwaittest
sigwaittest: wait PASS
sigwaittest: take PASS
sigwaittest: mask PASS
sigwaittest: PASS
```

父进程睡 20 tick 后发 SIGINT；子进程先拒绝空集合、未屏蔽集合和空/坏输出
指针，再在 `sigwait` 中阻塞等待父进程的信号。第二段给自己发 SIGINT，验证
已有 pending 的立即取走；最后读回屏蔽字不变。两段都确认 pending 0、
`last SIGINT` 和 handler 未运行。

F003.12 的 EINTR/`SA_RESTART` 用独立 `/restarttest`：

```text
fortuna> exec /restarttest
restarttest: start
restarttest: handler
restarttest: EINTR PASS
restarttest: handler
restarttest: SA_RESTART PASS
restarttest: PASS
```

父进程阻塞在 pipe read；子进程睡 5 tick 后关闭写端并退出，内核发 SIGCHLD。
flags=0 时第一次 read 返回 -3、handler 一次，第二次读到 EOF；`SA_RESTART`
下同一个 read 自动重执行后读到 EOF。测试程序不放可变全局，避免 `.bss` 落在
RX 用户代码页触发 store page fault；handler 只打印一行，用返回值和串口行数
判断执行次数。

F003.13 的备用信号栈用独立 `/altstacktest`：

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

程序把 SIGINT handler 注册为 `SA_ONSTACK`，配置 `0x81006000 + 0x800` 备用栈；
handler 根据 148 B 信号帧地址判断实际栈，并把 `sigreturn` 恢复的 `a0` 写成
不同标记。`user_sigaltstack(0,0,&old)` 关闭后确认旧区间，再发 SIGINT 时
handler 回退普通栈。

F003.14 的冻结/恢复用独立 `/stopconttest`：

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

父进程等子进程装好 SIGCONT handler 并写同步字节后 `kill(19)`，睡 3 tick 用
`user_proc_state` 按线程槽确认 PSTATE=6；`kill(18)` 后子进程重新运行并打印
handler；再次 `kill(19)` 后直接 `kill(9)`，`wait` 得到 `0x80000009`。

F003.15 的进程组/会话用独立 `/pgrptest`：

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

A `setpgid(0,0)` 自建组，C `setsid()` 新会话，B `setpgid(0,A_pid)` 加入 A 组；
父进程校验 A/B 组为 A、会话为 1，C 的 `pgid/sid` 都为 C 且会话组长改组失败。
`kill(-A,19)` 后 A/B 为 PSTATE 6、C 不受影响，`18` 恢复；`kill(-C,9)` 跨会话
返回 -1；`kill(-A,9)` 后 A/B 都以 `0x80000009` 退出。

F003.16 的输入重定向直接用 `sink` 验收：

```text
fortuna> sink < /README
This image has no block device yet.
Files live in kernel .rodata via ramfs.
redirect: fd0 <- /README
```

`|` 由 shell 自己 `fork`：子进程把 pipe 写端 `dup2` 到 fd1 后执行左侧命令；
父进程把读端 `dup2` 到 fd0 后执行 `sink`，读到 EOF 再 `wait`。当前只支持一段，
右侧固定 `sink`。`>` 先 `dup(1)` 保存 stdout，打开已有可写文件并 `dup2` 到
fd1，命令结束后恢复；不 truncate。`>>` 用 `FD_WRONLY|FD_APPEND` 打开已有
可写文件，`fd_open` 把 offset 设到 EOF，`dup2` 复制 append，fd1 的写走
`vfs_append_node`，旧内容保留。`<` 先 `dup(0)` 保存 stdin，打开已有可读
文件并 `dup2` 到 fd0，命令结束后恢复终端；`sink < /missing` 报
`redirect: not readable: /missing`。`>>` 也不 truncate、不创建文件，目标只读
时报 `redirect: not writable`。

F003.19 的删除用独立 `/unlinktest`：

```text
fortuna> exec /unlinktest
unlinktest: start
unlinktest: pair PASS
unlinktest: remove PASS
unlinktest: finish PASS
```

程序先对 `remove("/disk")`、`remove("/README")`、`remove("/disk/missing")`
确认失败；再创建 `unlink_a.txt`/`unlink_b.txt` 各写 4 B，删 A 后 A 不可打开、
B 仍能读到 `BBBB`，再删 B。第二段创建 `unlink.txt`、写入、删除，确认 reopen
失败，再同名重建、只读打开、删除并确认不可见。删除后 `ls` 不再列出这些文件，
重启 QEMU 也不复活；没有打开 fd 检查，删除后旧 fd 读写返回 -1。

```text
fortuna> exec /renametest
renametest: start
renametest: pair PASS
renametest: persist PASS
renametest: finish PASS
```

程序把 `rename_a.txt` 的 `AAAA` 改成 `rename_b.txt`，旧名打不开、新名可读，
追加 `BB` 后内容为 `AAAABB`；同名调用返回 0，目标已存在时拒绝且源文件保持
可读，删除目标后再改名成功。最后把 `KEEP` 改成 `rename_final.txt` 留在盘上，
重启后 `ls` 仍能看到、内容仍是 `KEEP`。无盘运行打印
`renametest: create FAIL`，不 panic。改名只改目录项和 VFS 节点名，不占用新槽。

F003.21 的 `/jobctltest` 验证控制终端和前台进程组。它先比较 fd0/fd2 的
`tcgetpgrp` 与 shell 的 `pgid`，再确认 fd9、pipe fd、关闭后的原 fd0、`pgid=0`
和 9999 都失败；
子进程 A 自建组后由父进程切前台组，A 收到 pipe 放行后看到自己的组，父进程
再切回；子进程 B `setsid()` 后 `tcget`/`tcset` 和父进程跨会话设置都返回 -1。
F003.27 的后台用例：C 用默认 SIGTTOU 在后台 `tcsetpgrp`，被停住且前台组不变，
父进程 SIGKILL 后 wait 得 `0x80000009`；D 屏蔽 TTOU 后同一调用成功并切组，
父进程读回确认，D 正常退出。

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

带盘和无盘输出相同。控制终端的 fd 必须仍是 `FD_TYPE_TTY`，控制会话固定为
PID 1。F003.25 的 `/ttictest` 接着验证后台读写拦截和 TSTP 默认停止：

```text
fortuna> exec /ttictest
ttictest: start
ttictest: TTIN PASS
ttictest: TTOU PASS
ttictest: TSTP PASS
ttictest: PASS
```

TTIN 子进程自建组后读 fd0，第一次读返回 -3 并停在 PSTATE 6，父进程按线程槽
确认后 `SIGKILL`，`wait` 得到 `0x80000009`。TTOU 子进程自建组后写 fd1，第一次
写返回 -3 并停住；父进程切前台组并 `SIGCONT`，子进程重试写成功后用 pipe 回报，
父进程再切回自己的前台组。TSTP 子进程由父进程 `kill(20)` 停住，`SIGCONT` 后
`SIGTERM` 终止，`wait` 得到 `0x8000000f`。三个默认动作都是停止，不是终止。

handler ABI 是 `handler(sig, frame)`，必须用 `user_sigreturn(frame)` 返回；
`frame` 由内核放在普通用户栈或备用栈上，不能直接 `ret`。`user_sigprocmask(how, mask, oldp)`
的 `how` 是 `SIG_BLOCK/SIG_UNBLOCK/SIG_SETMASK`，`oldp` 可为 0 或用户栈上的
`u32`；`SIGKILL/SIGSTOP` 不能真正屏蔽。

构建时 `shell.c` 先编译成普通对象，再用 `llvm-objcopy` 把 `.text/.rodata`
改名为 `.user.text/.user.rodata`，由内核链接器放到 `0x81000000`。
`exec.c`、`sigtest.c`、`pipetest.c`、`suspendtest.c`、`sigwaittest.c`、
`restarttest.c`、`altstacktest.c`、`stopconttest.c`、`pgrptest.c`、`unlinktest.c`、
`renametest.c`、`jobctltest.c`、`faulttest.c` 和 `ttictest.c` 用 `user.ld`
分别链接到 `0x81000004`，转成二进制后加 4 字节 `FEXE` 头，用 `xxd -i` 嵌进内核
`.rodata`，注册为 `/exec`、`/sigtest`、`/pipetest`、`/suspendtest`、
`/sigwaittest`、`/restarttest`、`/altstacktest`、`/stopconttest`、`/pgrptest`
、`/unlinktest`、`/renametest`、`/jobctltest`、`/faulttest` 和 `/ttictest`。

`SYS_EXEC` 成功后原 shell 已被替换；`exec.c` 打印一行后调用 `SYS_EXIT`，
`sigtest.c` 跑完测试后调用 `SYS_EXIT`，`pipetest.c`、`suspendtest.c`、
`sigwaittest.c`、`restarttest.c`、`altstacktest.c`、`stopconttest.c`、
`pgrptest.c`、`unlinktest.c`、`renametest.c`、`jobctltest.c`、`faulttest.c`、
`ttictest.c` 同样退出，都没有 shell 重启。
还没有 ELF、argv/envp、嵌套 handler 和完整 POSIX 作业控制；F003.21 已有 PID 1
控制会话和同会话前台组查询/设置，F003.25 已补后台 TTY 读写拦截和
`SIGTTIN/SIGTTOU/SIGTSTP` 默认停止；F003.27 已补 `tcsetpgrp` 后台检查、
wait 停止/继续事件、shell 4 槽作业表和 `jobs/fg/bg`，但没有 Ctrl-Z 行规程。
F003.23/F003.24 已把 U-mode 页错误转成
`SIGSEGV` 并增加 guard page；仍没有 COW 和按需分页。
无读端 pipe 已返回 `EPIPE(-32)`，`cmd >> path` 已支持追加重定向，FortunaFS
普通文件已可删除和同层重命名。
