# user

当前有四个 U-mode 程序和一个 header-only 用户库：

- `lib.h`：`syscall3/syscall4`、`user_write/user_puts/user_read/user_exit/user_exec/
  user_vfs_write/user_block_stat`，以及 fd/pipe/PID/fork/wait/signal/sleep/ppid
  /sigaction/sigreturn/sigprocmask 包装，不链接 libc。
- `shell.c`：交互 shell，链接 `0x81000000`，代码四页，栈
  `0x81004000..0x81004fff`。
- `exec.c`：第二个程序，链接 `0x81000004`，由 `SYS_EXEC` 从 ramfs 装入。
- `sigtest.c`：F003.5/F003.6 的独立信号测试程序，链接 `0x81000004`，注册为
  `/sigtest`；覆盖 `SIG_IGN`、block/unblock、SIGINT handler 内延迟投递、
  `sigreturn` 和 SIGCHLD handler。
- `pipetest.c`：F003.7 的独立 `SIGPIPE` 测试程序，链接 `0x81000004`，注册为
  `/pipetest`；父进程验证 `SIG_IGN` 下无读端写返回 -1，子进程验证
  `SIG_DFL` 下退出码 `0x8000000d`。

`shell.c` 提示符 `fortuna> `，命令：
`help/echo/uptime/ps/pid/fork/spawn/kill/wait/sig/ppid/orphan/sink/ls/cat/write/cache/
touch/append/truncate/exec/clear`，并支持 `cat /README | sink` 和
`cat /README > /disk/hello.txt`。
`SYS_READ` 阻塞等待终端行；shell 输出走 fd1，因此可以被 `dup2` 重定向。
`write` 用 fd `open/seek/write/close` 覆盖已有磁盘文件，`cache` 打印块缓存
计数和 `SYS_PIPE_COUNT` 的存活 pipe 数。

`spawn` 的 child 调 `SYS_SLEEP(1200)` 后阻塞，父进程打印 PID 并返回；
`kill <pid> [sig]` 默认 SIGTERM(15)，只允许给自己或直接子进程；
`wait <pid>` 回收 ZOMBIE 并打印退出码，若高位置 1 再打印 `sig N`；
`sig` 打印当前 pending 位图和 last signal。SIGCHLD 会被 `wait` 清掉，
所以子进程回收后 `pending` 为 0，`last` 通常显示 17。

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
sigtest: block handler
sigtest: mask PASS
sigtest: handler 1 queued
sigtest: handler 2
sigtest: PASS calls 2 pending 0
sigtest: chld
sigtest: SIGCHLD PASS calls 1
```

F003.7 的 `SIGPIPE` 用独立 `/pipetest`：

```text
fortuna> exec /pipetest
pipetest: ignore
pipetest: default
```

`pipetest` 的父进程把 `SIGPIPE` 设为 `SIG_IGN`，关闭 pipe 读端后写，
确认返回 -1 且 pending 为 0；随后 `fork` 子进程，子进程关闭读端、把
`SIGPIPE` 设为 `SIG_DFL` 后写，父进程 `wait` 得到 `0x8000000d`。

handler ABI 是 `handler(sig, frame)`，必须用 `user_sigreturn(frame)` 返回；
`frame` 由内核放在用户栈上，不能直接 `ret`。`user_sigprocmask(how, mask, oldp)`
的 `how` 是 `SIG_BLOCK/SIG_UNBLOCK/SIG_SETMASK`，`oldp` 可为 0 或用户栈上的
`u32`；`SIGKILL/SIGSTOP` 不能真正屏蔽。

`|` 由 shell 自己 `fork`：子进程把 pipe 写端 `dup2` 到 fd1 后执行左侧命令；
父进程把读端 `dup2` 到 fd0 后执行 `sink`，读到 EOF 再 `wait`。当前只支持一段，
右侧固定 `sink`。`>` 先 `dup(1)` 保存 stdout，打开已有可写文件并 `dup2` 到
fd1，命令结束后恢复；不 truncate、不支持 `<`。

构建时 `shell.c` 先编译成普通对象，再用 `llvm-objcopy` 把 `.text/.rodata`
改名为 `.user.text/.user.rodata`，由内核链接器放到 `0x81000000`。
`exec.c`、`sigtest.c` 和 `pipetest.c` 用 `user.ld` 分别链接到 `0x81000004`，
转成二进制后加 4 字节 `FEXE` 头，用 `xxd -i` 嵌进内核 `.rodata`，注册为
`/exec`、`/sigtest`、`/pipetest`。

`SYS_EXEC` 成功后原 shell 已被替换；`exec.c` 打印一行后调用 `SYS_EXIT`，
`sigtest.c` 跑完测试后调用 `SYS_EXIT`，`pipetest.c` 同样退出，都没有 shell
重启。还没有 ELF、argv/envp、`SA_RESTART`、备用信号栈、
`sigpending/sigsuspend/sigwait` 和 `EPIPE` errno。
