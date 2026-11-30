# 进程上下文完整化路线

本文主体讨论 ring3 用户进程，不把 `control/render/idle` 这三个静态内核任务当成完整进程；P8/P9 的动态内核线程单独列为 ring0 调度实体，它没有 PCB/线程组，生命周期由 `kthread_create/exit/join` 和 grace 兜底回收管理。

P1 建立用户进程 PCB、PID、父子关系、退出码和 `fork/exit/wait/reap` 闭环。P2.1 把地址空间推进到“255 页物理池 + 6 个 VMA + brk + guard + copyin/copyout”。P2.2 完成 COW fork 与物理页引用计数。P3.1 完成用户同步异常的默认终止、信号 pending/SIGCHLD、wait status 编码和 V 页信号视图；P3.2 在默认终止之上加入每进程 handler 表、用户栈 signal frame、`sigreturn`，并修复第二次 fork 时已有 COW 页丢失 COW 位的问题；P4.1 加入内嵌 flat 镜像 `exec`，保留 PID/任务槽，替换用户 AS、入口、栈和信号状态；P4.2 给 `exec` 增加 `argv/envp` 解析、字符串迁移和 SysV 初始栈；P4.3 增加每进程 fd 表、匿名 pipe、`pipe/read/write/close`，并证明 exec 后 fd 表继续有效；P4.4 把 fd 0/1 接到 console 字符设备，验证键盘输入、VGA/COM1 输出、fork 继承和 close 边界。P7.0 增加 `spawn(image_id,argv,envp)`：不经过 fork，直接为当前进程创建独立 AS/PCB/内核栈/用户栈的子进程，D lane 用 image 1 子进程和 wait(10) 做闭环。P7.1 增加最小线程组：`clone` 只共享 VM/FILES/SIGHAND/THREAD，`task` 拥有独立 TID/内核栈/用户栈/FPU，`thread_exit` 只结束当前任务，`thread_join` 回收同组任务，最后一个活线程退出才让进程进入 ZOMBIE。P7.2 增加 `thread_detach`：detached 线程退出后由调度器延后回收任务槽/内核栈，之后 `thread_join` 返回 -1。P7.3 验证主线程先退、worker 继续并 join 主线程，同时把所有非法 join/detach 参数压回 -1。P7.4 验证主线程不 join、以 ZOMBIE 留在组内，worker A 退出后 worker B 作为最后活线程退出，由父 `wait` 的 `process_reap()` 一次性回收整组任务槽。P7.5 把 `wait` / `thread_join` 从 `task_yield_wait()` 轮询改成真正的 `BLOCKED -> WAKE`：在 `cli` 窗口内重查条件后写 `TASK_BLOCKED` 并进门，调度器只在任务已实际转 ZOMBIE 后唤醒同组 join 等待者和父进程组，避免 lost wake。P8 把同样的阻塞/唤醒语义用到 ring0 动态内核线程：`kthread_create` 运行时申请任务槽、TID 和栈池 4KB 栈，`kthread_exit` 只结束当前任务，`kthread_join` 等到目标真正 ZOMBIE 后读退出码并释放动态栈/TID/任务槽；`task_reap()` 跳过 kthread，静态 control/render/idle 仍使用固定栈。P9 补上未 join kthread 的泄漏兜底：ZOMBIE 后记录 `zombie_ticks`，过 100 tick grace 且没有任何任务在 `kthread_wait_tid` 上等它时，由调度器回收动态栈/TID/任务槽。P11.1 把阻塞等待补上超时：`task_struct` 增加 `wake_tick`，PIT 每 tick 扫描到期 BLOCKED 任务；新增用户态 `eax=24 sleep(ticks)` 与 `eax=25 wait_timeout(pid,status,ticks)`，条件满足优先于超时。P11.2 增加优先级生命周期：`eax=26 getpriority(tid)`、`eax=27 setpriority(tid,priority)`，`tid=0` 表示当前任务，0 最高、3 最低；用户态只能操作 user 任务，fork 子进程和 clone 线程继承调用者优先级。P11.3 增加对象等待队列与带 tick 上限的阻塞 I/O：保留 `eax=15 read` / `eax=16 write` 的非阻塞语义，新增 `eax=28 read_block` / `eax=29 write_block`；pipe 读写与 console 输入各挂等待队列，`task_block_on()` 在关中断窗口内重查条件、关中断入 BLOCKED，超时由 PIT tick 唤醒。P11.4 把 idle 从“固定 12% 份额的普通 READY 任务”改成真正的空闲任务：只要存在非 idle 的 READY 任务，`task_pick_next()` 就不选 idle；只有全系统没有非 idle READY 时才选 idle，`proc_idle` 执行 `sti; hlt` 停机。I 键制造 40 tick 的无其它 READY 探针，C 页新增 `IDLE hlt` 统计；K 键 block/wake 保留。P11.5 把“每个 PIT tick 都重选任务”改成显式时间片：`task_struct` 增加 `slice_left`，IRQ0 每 tick 只记账并递减，片未尽直接返回当前帧，片归零才调用 `task_pick_next()`；C 页新增 `QUANTUM` 与 `EXP`，用 CPU-bound duel 证明 4 tick 片到期才抢占。P11.6 把对象等待队列从 16 槽广播改成 ticket FIFO + 定向唤醒：每个队列只保存单调票据分配器，等待者首次 BLOCKED 取 `wait_ticket`，`wait_queue_wake_one()` 选票据最小的 BLOCKED 成员置 READY；条件重查失败再次阻塞时保留原票据，关闭/EOF 等终止条件仍走 `wake_all`。P11.7 把 pending signal 接入阻塞点：`task_block_until/task_block_until_timeout/task_block_on` 在条件不满足时取走一个 pending 位并以内部码 2 返回，`read_block/write_block/sleep/wait/wait_timeout/thread_join` 统一返回 -3（EINTR）；条件优先于超时、超时优先于信号，同一 tick 的 deadline 先返回。

## 一、P3.1/P3.2/P4.1/P4.2/P4.3/P4.4/P5.1/P5.2/P5.3/P6.0/P7.0/P7.1/P7.2/P7.3/P7.4/P7.5/P8/P9/P10/P11.1/P11.2/P11.3/P11.4/P11.5/P11.6/P11.7 现在的实现

| 能力 | 当前实现 | 位置 |
| --- | --- | --- |
| 用户同步异常 | `#DE/#BP/#UD/#GP` 由 `exception.c` 唯一分发；`#PF` 仍由 `page_fault.c` 独占 | `arch/x86/cpu/exception/exception.c` |
| 异常入口 | `exception_de/bp/ud/gp_stub` 统一压出与 `struct irq_frame` 对齐的帧；`#DE/#BP/#UD` 补 `err=0`，`#GP` 使用 CPU 压入的 error code | `loader.asm` |
| 异常映射 | `#DE -> SIGFPE(8)`、`#BP -> SIGTRAP(5)`、`#UD -> SIGILL(4)`、`#GP -> SIGSEGV(11)` | `exception.c` |
| 默认动作 | 没有 handler 时，CPL3 异常记录现场后 `process_terminate_current(sig)`，再 `task_exit()`；CPL0 非 #PF 异常进入诊断停机 | `exception_dispatch()` |
| 用户 handler | P3.2 每进程 `sigactions[32]`：handler、mask、flags；`0` 默认终止、`1` 忽略、其他值是用户 VA | `include/kernel/proc.h`、`process.c` |
| signal frame | P3.2 在用户栈低地址放 trampoline 返回地址，随后保存原 GPR 与 `eip/cs/eflags/esp/ss`、`sig/old_mask/magic` | `process_signal_deliver()` |
| sigreturn | P3.2 `eax=12` 从用户栈读回 frame，恢复 GPR/iret 帧和旧 mask；handler 用 `ret` 进入 trampoline | `process_sigreturn_current()` |
| handler 继承 | `fork` 复制父进程 `sigactions` 与 `sig_mask`，不复制 pending；`sig_handled` 从 0 开始 | `process_fork()` |
| 信号常量 | `SIGILL 4 / SIGTRAP 5 / SIGFPE 8 / SIGSEGV 11 / SIGCHLD 17` | `include/kernel/proc.h` |
| P3.2 系统调用 | `eax=11 sigaction(sig,handler,mask)`、`eax=12 sigreturn()`；复用 `int80_stub` 返回同一 `irq_frame` 的路径 | `arch/x86/cpu/syscall/syscall.c` |
| P4.2 exec | `eax=13 exec(image_id,argv,envp)`；`process_exec_current()` 先在旧 AS 解析两个向量，再建新 AS、构造 `argc/argv/envp` 新栈、切 CR3、更新任务 AS 指针、重置帧和信号状态、释放旧 AS；只接受镜像 1 | `kernel/proc/process.c`、`syscall.c` |
| P4.2 exec 元数据 | `struct process.image_id/exec_argc/exec_envc`：ring3=0、exec=1；`fork` 继承。P10 前 `reap` 保留墓碑，P10 后摘要进入 exit ring、PCB 清零；`process_image_id(pid)` 与 `process_exec_counts(pid)` 先查活 PCB，再回退最新 ring | `include/kernel/proc.h`、`process.c` |
| P4.2 任务 AS 指针 | `task_set_space()` 是 exec 更新任务持有 AS 的唯一入口；CR3 切换仍归 `address_space` | `kernel/task/task.c` |
| P4.3 fd 表 | PCB 内嵌 `struct proc_fd_table fds`，8 槽；fd 0 为 console 读、fd 1 为 console 写，pipe 从 2 起；`kind` 区分 console 与 pipe；`fork` 复制，pipe 端点 acquire、console 端点继承；exec 保留、exit/terminate/reap 关闭 | `kernel/proc/fd/fd.c`、`include/kernel/proc/fd.h` |
| P4.3 pipe | 4 个对象、每对象 64 字节非阻塞环形缓冲；`refs/readers/writers` 控制生命周期；空读有写端 `-1`、写端全关 `0`、满写 `-1` | `kernel/ipc/pipe/pipe.c` |
| P4.3 系统调用 | `eax=14 pipe(ebx=user u32[2])`、`15 read(ebx=fd,ecx=buf,edx=count)`、`16 write`、`17 close(ebx=fd)`；失败统一 `-1` | `syscall.c`、`fd.c` |
| P4.3 exec 镜像 2 | `user/exec-pipe/exec_pipe.asm` 从 `argv={"pipe","writer","FD=3"}` 取 fd，向继承写端写 `PIPE`，成功 `exit(12)`；失败码 26..31 | `process.c`、`user/exec-pipe/` |
| P4.4 console | `drivers/console/console.c`：16 字节 ASCII 输入队列、8×64 输出行缓存、COM1 镜像、scan/push/drop 统计；`read(0)` 非阻塞，`write(1)` 最多 64 字节 | `drivers/console/console.c` |
| P4.4 fd 0/1 | 新用户进程创建后安装 fd0 读、fd1 写；`fork` 复制父表，`exec` 保持，`close` 只清本进程句柄；console 端点不参与 pipe 引用计数 | `kernel/proc/fd/fd.c`、`process.c` |
| P4.4 X 页 | mode 4 父进程 fork 后关闭自身 0/1，子进程继续读键并写 `CON:<key>` / `FD01 OK`，`exit(14)`；页面显示 close 结果、输入队列、输出行和 UART 字节 | `app/console/demo`、`app/console/render` |
| P7.0 spawn | `eax=18 spawn(image_id,argv,envp)`：当前 ring3 进程直接创建独立子进程，不复制父 AS；父 AS 解析参数，子进程新建 AS/内核栈/PCB，复制 fd 表后以 `0x400000` 入口发布；父 wait 回收。D lane spawn image 1，子进程 exit(10)，V 页写 `SPAWN OK` | `kernel/proc/process.c`、`arch/x86/cpu/syscall/syscall.c`、`user/ring3/ring3.asm` |
| P7.1 线程组 | `process` 是资源组，`pid` 为 TGID；`task` 是调度实体，`pid` 为 TID，新增 `tgid`。`task_create_thread_user()` 复用 `task_create_common()`，共享 `proc->space`，只分配任务槽、TID、内核栈；线程栈顶由调用方提供 | `kernel/task/task.c`、`include/kernel/task.h` |
| P7.1 clone | `eax=19 clone(ebx=entry, ecx=user_stack, edx=flags, esi=arg)`；只接受 `PROC_CLONE_VM|FILES|SIGHAND|THREAD`（`0x00010D00`），不实现 `CLONE_FS`；共享当前 AS/fd/信号表，不分配 process 槽，不复制 AS/fd；初始帧 `eax=arg` | `kernel/proc/process.c`、`syscall.c` |
| P7.1 thread exit/join | `eax=20 thread_exit(code)` 只把当前任务置 ZOMBIE；最后一个活线程退出才 `process_exit_current()`。`eax=21 gettid()` 返回当前 TID。`eax=22 thread_join(tid,status)` 只接受同组、非当前、已 ZOMBIE 的线程，复制退出码后 `task_reap_thread()` 回收任务槽和内核栈 | `kernel/proc/process.c`、`kernel/task/task.c`、`syscall.c` |
| P7.1 线程组边界 | `process_exit_current/terminate_current` 先 `task_terminate_threads()` 再关闭 fd；`process_reap()` 用 `task_release_process_threads()` 释放整组任务槽；`process_alive()` 按活线程数；`process_exec_current()` 拒绝多线程 exec；`process_snapshot()` 优先返回非 ZOMBIE 线程并暴露 `tid/thread_count` | `kernel/proc/process.c`、`kernel/task/task.c` |
| P7.2 thread_detach | `eax=23 thread_detach(ebx=tid)` 只接受同组 TID；`task.detached=1` 后 `thread_join` 返回 -1；线程退出为 ZOMBIE 时，`task_reap_detached()` 在调度器下一次切换中回收非 current 的 detached 任务槽与内核栈；当前退出线程的栈等下一次切换再回收 | `kernel/task/task.c`、`kernel/proc/process.c`、`syscall.c` |
| P7.3 leader-first exit | 主线程 `thread_exit(code)` 时若 `task_process_live_threads(self)>1`，只把当前任务置 ZOMBIE，进程保持 LIVE；worker 继续被调度，可 `thread_join` 已退出的主 TID，复制 status 后回收其任务槽/内核栈；最后活线程退出时才走 `process_exit_current()`。非法参数矩阵 `join(0/-1/self/99)` 与 `detach(0/-1/99)` 全部返回 -1 | `kernel/proc/process.c`、`kernel/task/task.c`、`syscall.c` |
| P7.4 group reclamation | 主线程创建两个 worker 后不 join 直接 `thread_exit(0)`，主任务以 ZOMBIE 留在组内；A 退出 5，B join A 得到 status 5 后作为最后活线程 `thread_exit(7)`，触发 `process_exit_current()`；父 `wait` 得到 7 后 `process_reap()` 调 `task_release_process_threads()` 一次性释放组内所有任务槽/内核栈，包括未 join 的主 ZOMBIE | `kernel/proc/process.c`、`kernel/task/task.c`、`user/ring3/ring3.asm` |
| P7.5 block/wake | `task_block_until(ready,ctx)` 在 `pushf; cli` 后重查 `ready(ctx)`：已满足则恢复 flags 返回 0；否则写 `TASK_BLOCKED`、`SCHED_BLOCK` 后 `int $0x40`，唤醒返回 1，状态/调度失败 -1。`process_wait()` 与 `process_thread_join_current()` 使用各自的 `proc_wait_ready/proc_join_ready` 在外层继续扫描；调度器在 `prev->state == TASK_ZOMBIE` 后调 `process_notify_task_zombie()`，先 `task_wake_process(proc)`，进程整体 ZOMBIE 时再唤醒父进程组。全局 `wait_block_total/wait_wake_total/join_block_total/join_wake_total` 只统计 wait/join 的实际阻塞与唤醒 | `kernel/task/task.c`、`kernel/proc/process.c`、`include/kernel/task.h`、`include/kernel/proc.h` |
| P8 dynamic kthread | `kthread_create()` 从 `kernel_stack_alloc()` 取 4KB 动态栈，经 `task_create_kernel_arg()` 建带 `kthread=1` 的 ring0 任务并保存 fn/arg；`kthread_exit(code)` 置退出码后 `task_exit()`。`task_reap()` 跳过 kthread ZOMBIE，`kthread_join(tid,&status)` 先登记 `kthread_wait_tid`，再用 `task_block_until()` 等目标 ZOMBIE；调度器在 `prev->kthread` 转 ZOMBIE 后按 TID 唤醒 joiner。join 读出 status 后由 `task_reap_kthread()` 释放动态栈、PID 和任务槽。kthread 不创建 PCB，不进入 process 线程组 | `kernel/task/kthread/kthread.c`、`kernel/task/task.c`、`include/kernel/kthread.h` |
| P9 kthread 泄漏兜底 | 任务转 ZOMBIE 时记录 `zombie_ticks`；调度器每轮调 `kthread_reap_unjoined()`，`task_reap_unjoined_kthread(now,100)` 跳过 current、未满 grace 和有 `kthread_wait_tid` 等待者的目标，其余释放 4KB 动态栈、TID、任务槽。`kthread_stats` 增加 `auto_reaped`，`reaped` 是 join+兜底总回收数，`live=created-reaped`。唤醒 joiner 时保留 `wait_tid`，`kthread_join` 在 reap 成功后才清 | `kernel/task/task.c`、`kernel/task/kthread/kthread.c`、`include/kernel/kthread.h`、`include/kernel/task.h` |
| P10 PCB 清零 | `struct process` 删除每进程 `reaped[2]`，改为全局 `exit_ring[4]`；`process_reap()` 先保存 `pid/ppid/exit_code/term_sig/image_id/argc/envc/comm`，再 `proc_zero()`，PCB 槽真正回到 `PROC_FREE`，不再保留 DEAD 墓碑。`process_reaped_exec()`、`process_image_id()`、`process_exec_counts()` 和 `proc_reusable_child_pid()` 都改从 ring 读取 | `kernel/proc/process.c`、`include/kernel/proc.h`、`app/user/render/slots.c` |
| P11.1 定时阻塞 | `task_struct` 增加 `wake_tick`；`task_block_until_timeout(ready,ctx,ticks)` 进入时固定 deadline，`cli` 窗口内先查条件、再查 `(int)(tick_total-deadline)>=0`，否则写 BLOCKED + wake_tick 后进门；PIT IRQ0 每 tick 调 `task_wake_expired()` 把到期任务改 READY。`task_sleep_ticks()` 导出 `eax=24`，`process_wait_timeout()` 导出 `eax=25`；`ticks=0` 只做一次非阻塞查询 | `kernel/task/task.c`、`kernel/proc/process.c`、`arch/x86/cpu/syscall/syscall.c`、`user/ring3/ring3.asm` |
| P11.2 优先级生命周期 | `task_priority_get(tid)` / `task_priority_set(tid,priority)` 只改后续 PIT 记账权重，不重算历史 `vruntime`；0..3 越界返回 -1，ZOMBIE 不接受 set，用户态不能改 control/render/idle。`eax=26 getpriority(ebx=tid)` 返回 0..3/-1，`eax=27 setpriority(ebx=tid,ecx=priority)` 返回 0/-1；`tid=0` 取当前任务。fork 继承父任务优先级，clone 线程继承当前线程优先级，D lane 验证父 P1、子 P3、clone P2 | `kernel/task/task.c`、`kernel/proc/process.c`、`arch/x86/cpu/syscall/syscall.c`、`include/kernel/task.h`、`user/ring3/ring3.asm` |
| P11.3 对象等待队列 / 阻塞 I/O | `struct wait_queue { u8 wake_seq; }`；`task_block_on(q,ready,ctx,ticks)` 在 `cli` 窗口内先重查条件、再查 deadline，才置 BLOCKED + `wake_tick` + `waitq`；`wait_queue_wake_all()` 扫 16 槽把 `waitq==q` 的 BLOCKED 任务改 READY，只改状态不切任务。pipe 增加 `read_wq/write_wq`，console 输入增加 `input_wq`；`proc_fd_read_block/write_block` 做用户范围校验与 copyin/copyout。新增 `eax=28 read_block(ebx=fd,ecx=buf,edx=len,esi=ticks)`、`eax=29 write_block`：成功字节数、EOF 0、错误 -1、超时 -2，`ticks=0` 等价非阻塞；旧 `eax=15/16` 语义不变。image 3 独立镜像 @ 0x400000 验收三段阻塞路径 | `include/kernel/task.h`、`kernel/task/task.c`、`kernel/ipc/pipe/pipe.c`、`drivers/console/console.c`、`kernel/proc/fd/fd.c`、`arch/x86/cpu/syscall/syscall.c`、`user/exec-io/exec_io.asm` |
| P11.4 idle 停机 | `task_set_idle_task()` 在 idle 创建后登记静态 `idle_task`；`task_pick_next()` 同时收集非 idle 的 `best` 和 `idle_best`：只要存在非 idle READY 就返回 `best`，只有全系统没有非 idle READY 时才返回 `idle_best`。`proc_idle` 被选中后执行 `task_note_idle_hlt(); sti; hlt`，不再忙等 `task_yield`。I 键（扫描码 `0x17`）把 control/render 主动置 BLOCKED 40 tick，制造“无其它 READY”窗口；到期由 idle 唤醒两者、清 phase 后 yield。C 页显示 `IDLE hlt <count>`；B 键 block/wake 保留，并由 `task_force_idle_demo()` 强制选中 idle 一次 | `include/kernel/task.h`、`kernel/task/task.c`、`app/arm/app/app.c`、`app/arm/render/render.c` |
| P11.5 显式时间片 | `TASK_SLICE_TICKS=4u`（100Hz 下 40ms）；`task_struct` 增加 `slice_left`，`task_boot/task_create_common/task_pick_next` 把它初始化为 4。IRQ0 每 tick 仍做 `tick_total++/task_wake_expired/cpu_ticks/vruntime`，之后递减 `slice_left`；片仍大于 0 时 `tick_defer_total++` 并直接返回当前 `irq_frame`，不调用 `task_pick_next()`；片到 0 时 `slice_expire_total++` 才进入原调度路径。`task_slice_stats()` 导出 quantum/expires/defers，C 页显示 `QUANTUM 4t` 与 `EXP <n>`；RT-1 第一刀保留这套片语义，只在 `need_resched` 时旁路。 | `include/kernel/task.h`、`kernel/task/task.c`、`app/arm/render/render.c` |
| P11.6 等待队列 ticket FIFO | `struct wait_queue` 从 `u8 wake_seq` 改为 `u32 next_ticket + u32 wakes`；`task_struct` 增加 `u32 wait_ticket`。`wait_queue_init()` 把 `next_ticket` 初始化为 1，`wait_ticket_alloc()` 单调分配；`task_block_on()` 首次入队取票并统计队列深度，虚假唤醒后重查失败再次阻塞时保留原票据。`wait_queue_wake_one()` 线性扫 16 槽，用有符号差值比较票据、处理回绕，只把票据最小的 BLOCKED 成员置 READY，不清其票据；条件满足/超时/退出/广播时才清。pipe 读消费后定向唤醒写者、仍有数据再唤醒下一个读者，写入后只唤醒一个读者；console 输入只唤醒一个读者，仍有积压再唤醒下一个；pipe release 的关闭/EOF 继续 `wake_all`。`task_wq_stats(blocks,wake_one,wake_all,max_depth)` 导出 C 页 `WQ blk/one/all/dep` | `include/kernel/task.h`、`kernel/task/task.c`、`kernel/ipc/pipe/pipe.c`、`drivers/console/console.c`、`app/arm/render/render.c`、`user/exec-io/exec_io.asm` |
| P11.7 可中断阻塞 EINTR | 新增 `process_signal_take_current()`：按信号号取走当前进程最低位 pending 并清 bit，0 表示无信号。`task_block_until/task_block_until_timeout/task_block_on` 在条件不满足时检查 pending，命中则清 `waitq/wait_ticket/wake_tick`、递增 `eintr_total`、返回内部码 2；条件优先于 deadline，deadline 优先于信号。`task_sleep_ticks`、`pipe_read_block/write_block`、`console_read_block`、`process_wait_common`、`process_thread_join_current` 把内部码 2 映射为 -3；syscall case 22 保留 -3，不压成 -1。C 页第 22 行显示 `EINTR <n>`；image 3 用 SIGCHLD 分别打断 sleep/read_block/write_block/wait_timeout/thread_join | `include/kernel/task.h`、`include/kernel/proc.h`、`kernel/task/task.c`、`kernel/proc/process.c`、`kernel/ipc/pipe/pipe.c`、`drivers/console/console.c`、`arch/x86/cpu/syscall/syscall.c`、`app/arm/render/render.c`、`user/exec-io/exec_io.asm` |
| P11.8 kill 与异步信号投递 | 新增 `eax=30 kill(pid,sig)` 与 `eax=31 sigaction_flags(sig,handler,mask,flags)`；旧 `eax=11 sigaction` 等价 flags=0。`kill` 只允许 self 或直接子进程，`sig=0` 做存在性检查，拒绝 SIGSTOP；目标 LIVE 时置 pending + `task_wake_process()`。P11.7 的阻塞点改为 `process_signal_peek_current()`，只探测不清 bit；真正消费移到返回用户态前的 `process_signal_deliver_async()`，按 IGN/DFL/handler 处理，一次投递一个。`process_signal_restart_prepare()` 在阻塞 syscall 返回 -3 时，若最低位 pending 有用户 handler 且带 `SA_RESTART`（0x10000000），把 `eip-2` 的 `CD 80` 帧回退并把 `eax` 还原成原 syscall 号，sigreturn 后重执行。`loader.asm` 在 int80 和 PIT/task 返回用户态前各投递一次 | `include/kernel/proc.h`、`kernel/proc/process.c`、`kernel/task/task.c`、`arch/x86/cpu/syscall/syscall.c`、`loader.asm`、`user/exec-io/exec_io.asm` |
| P11.9 CFS-lite | `task_weight()` 改为 `1 << (TASK_PRIORITY_MAX - priority)`，0..3 对应 8/4/2/1；新增静态 `u64 min_vruntime`，只统计非 idle READY/RUNNING，唤醒路径统一先把 `vruntime` 钳到下界；新任务/fork/clone 从下界起跑。仍固定 4 tick 片，所有权重为正，低优先级不会 FIFO 饥饿。A1 4 任务 52.80/26.40/13.60/7.20，2 任务 88.80/11.20 | `kernel/task/task.c`、`app/arm/app/app.c`、`app/arm/render/render.c`、`README.md`、`PROCESS.md` |
| P11.10 RT-1 第一刀 | `task_struct` 增加 `int rt`；新增 `task_set_rt()`、静态 `need_resched`/`wake_resched_total`，所有 READY 唤醒路径调用 `task_note_wake()`：当前 idle、目标 RT 或目标优先级更高时置位。IRQ0 在片未尽时若 `need_resched` 则绕过 `tick_defer` 进入原 `task_pick_next()`；后者先选 RT 再选 fair。PIT 仍 100Hz，未做 1kHz/CBS。`RT_STAT` 增加 `wresched`。确定性 `-icount` 口径 4/8 后台最大延迟 19/22us、抖动 185/365us、零 miss/overrun；宿主墙钟在 0.5ms 定时器分辨率下 4/8 后台最大延迟 201/405us、抖动 705/820us、零 miss。12 后台单独报告。正常 A1 份额不变 | `kernel/task/task.c`、`include/kernel/task.h`、`app/rtbench/rtbench.c`、`tests/kernel/rt/run-rt.sh`、`tests/kernel/rt/run-rt-host.ps1`、`PROCESS.md`、`PERFORMANCE.md`、`tests/kernel/rt/README.md` |
| P11.11 RT-2 CBS 预算 | `task_struct` 增加 `rt_budget_cycles/rt_budget_left/rt_budget_last_tsc/rt_throttle_until/rt_period_ticks/rt_throttled`；新增 `task_set_rt_budget()`、`task_rt_budget_begin/end/expire/tick()` 和 `budget_overrun/throttle` 汇总。RT 唤醒重置预算，`task_pick_next()` 跳过 `rt_throttled`，tick 补满时置 `need_resched`；非 tick 退出也结清预算。`RT_BUDGET=0` 保持 RT-1，`RT_BUDGET=1` 开账本，`RT_WORK_US=1800` 正常控制，`RT_BUDGET_ONESHOT=1` 才启用 PIT 2ms one-shot。`RT_STAT` 增加 `enforce/oneshot/budget_overrun/throttle`。确定性 4/8 后台正常 1.8ms 均零 miss、零预算超限；宿主 4 后台零 miss、最大延迟 285us，但宿主停顿造成 `budget_overrun=6..7` 误报。**tick 级账本不能在 2ms 处硬切**，3ms 恶意场景仍执行 3000us；PIT one-shot 确定性可用、宿主不稳定，默认关闭。 | `include/kernel/task.h`、`kernel/task/task.c`、`include/arch/x86/interrupt.h`、`arch/x86/cpu/interrupt/interrupt.c`、`app/rtbench/rtbench.c`、`tests/kernel/rt/run-rt.sh`、`tests/kernel/rt/run-rt-host.ps1`、`PROCESS.md`、`PERFORMANCE.md`、`tests/kernel/rt/README.md` |
| P14.1 fair 静态最小堆 | fair READY 任务从 16 槽线性扫描改为静态最小堆：`fair_heap[16]`/`fair_pos[16]`/`fair_n`，键 `(vruntime, 槽号)`；`task_make_ready()` 入堆，`task_make_running()`、阻塞、退出、清零出堆；RT/idle/RUNNING 不进堆；`task_pick_next()` 先选 RT，再取堆顶，堆空才选 idle。A1 四任务仍 52.80/26.40/13.60/7.20。BSS 余量耗尽后 boot 第二段 104→112 扇区、总 232→240、窗口到 `0x9E000` | `kernel/task/task.c`、`boot.asm`、`kernel.ld`、`config/memory.h`、`Makefile` |
| P14.2 能力接口 ACK | 新增 `0x07` 通用回执帧，payload `[cmd,result,state,fault]`；`cmd` 1 J/2 B/3 R/4 F/5 P，`result` 0 OK/1 REJECTED/2 UNSUPPORTED；P 回执填当前 path state/fault，其它填 0。CAPS flags 增加 bit3 ACK（实测 15）。`?` 只回 0x06，不回 ACK；`F` 从只置全量标志改为返回 `UART_CMD_FULL` 并回 ACK。UART 层因长度/关节数越界丢弃的帧仍不回 ACK | `include/kernel/capability.h`、`kernel/capability/capability.c`、`include/drivers/serial/uart.h`、`drivers/serial/uart/uart.c`、`app/arm/app/app.c`、`docs/kernel/capability-interface.md` |
| wait status | 正常退出保留原退出码（`exit(7) -> 7`）；信号终止为 `0x80000000` 按位或 `sig`（`#DE -> 0x80000008`） | `PROC_WAIT_STATUS()` |
| PCB 信号字段 | `pending/last_sig/term_sig/sig_count/sigchld_count`；`process_info` 同步暴露 | `kernel/proc/process.c` |
| pending 位图 | `pending |= 1u << (sig - 1)`；只记录 1..31 号信号，不在这里改进程状态 | `proc_signal_pending()` |
| SIGCHLD | 子进程正常退出或被信号终止都 `proc_notify_parent()`；父进程 LIVE 时置 SIGCHLD pending | `proc_notify_parent()` |
| wait 消费 | `process_wait()` 取走 ZOMBIE 后清父进程 SIGCHLD pending；`process_reap()` 把退出摘要写进 exit ring 后立即清零 PCB，V 页改读 ring 的最近记录 | `process_wait()` / `process_reap()` / `process_exit_snapshot()` |
| 用户态 #PF | 不可恢复的 guard/RO/非法 #PF 改走 `process_terminate_current(SIGSEGV)`；C/F 显示 `SIG11` 而不是 `EXIT 142` | `page_fault.c` |
| PID 复用 | `process_fork()` 从 exit ring 取该父进程最近退出的直接子 PID，再 `task_pid_reserve_hint()`；不再依赖 DEAD 墓碑 | `proc_reusable_child_pid()`、`task_pid_reserve_hint()` |
| 调度记账 | 普通 `task_yield()` 不记 vruntime，保持演示与轮询推进速度；`process_wait()` / `thread_join` 改用 `task_yield_wait()`，先按 `WEIGHT_QUANTUM / weight` 记当前任务 vruntime 再切走，避免低 vruntime 的等待者饿死被等任务 | `kernel/task/task.c`、`kernel/proc/process.c` |
| V 页 | 标题 `AEVUM / COW FORK + SIGNALS + PHYS`；PCB 表回收后槽直接显示 `FREE`；`SLOT` 页底部 `exit <pid> st <status>` 读 exit ring 最新记录；`ADDRESS` 页 `REAP0/REAP1` 仍读该父进程最近两次回收 | `app/user/render/render.c`、`slots.c`、`address.c` |

槽位预算：`TASK_MAX=16`（3 个静态内核任务 + 动态 kthread/用户任务/线程 + 余量）、`PROC_MAX=12`、`AEVUM_AS_MAX=12`（exec 期间旧 AS、新 AS、fork 子 AS 同时存在）、`PID_MAX=31`；P7.1 的线程 TID 与进程 TGID 共用 1..31 的 `pid_map`，每个线程另占一个任务槽和一个 4KB 内核栈；P8 的 kthread 同样占一个任务槽、一个 TID 和一个 4KB 动态栈，但没有 PCB。P10 增加全局 `PROC_EXIT_HISTORY=4` 的 exit ring，每槽 48B，共 192B；同时删掉每 PCB 的 `reaped[2]`（12×32B），BSS 净减 192B。P4.3 另加 `PROC_FD_MAX=8`、`PROC_FD_FIRST=2`、`PIPE_MAX=4`、`PIPE_CAPACITY=64`；P4.4 加 `CONSOLE_INPUT_MAX=16`、`CONSOLE_LINES=8`、`CONSOLE_LINE_MAX=64`、`CONSOLE_WRITE_MAX=64`。
用户内核栈顶 A `0x201000`、B `0x202000`、C `0x203000`、D `0x204000`、E `0x205000`、F `0x206000`。
物理池仍为 `0x100000..0x1FEFFF` 的 255 页位图池。

### 异常与信号的状态机

1. 用户指令触发 `#DE/#BP/#UD/#GP`：CPU 压 error code（`#DE/#BP/#UD` 没有，由 stub 补 0），`exception_dispatch()` 记录 `vector/eip/err/cr2/comm`。
2. 查 handler：`process_signal_deliver()` 读当前进程 `sigactions[sig]`。没有 handler 走第 3 步默认终止；有用户 handler 时在用户栈写 signal frame，把 `irq_frame` 改成 `eip=handler`、`user_esp=frame_addr`，`exception_common` 直接 `iret` 进 handler。
3. 默认动作：`process_terminate_current(sig)` 把当前进程置 ZOMBIE，`exit_code = PROC_WAIT_STATUS(sig)`，`term_sig = sig`，自身 pending 置位，父进程置 SIGCHLD；随后 `task_exit()`。
4. `sigreturn`：handler 执行 `ret` 弹出 frame 第一个槽的 trampoline 地址，trampoline 执行 `eax=12 int 0x80`；`process_sigreturn_current()` 从 `frame->user_esp` 读回保存的 GPR/iret 帧，回到除零后的指令。
5. 父进程 `wait`：找到 ZOMBIE 后把 `exit_code` copyout 到用户 status，回收任务/AS/PID/栈，清父进程 SIGCHLD pending。
6. 回收：P10 前 `process_reap()` 保留 DEAD 墓碑；P10 后先把 `pid/ppid/exit_code/term_sig/image_id/argc/envc/comm` 写进 exit ring，再 `proc_zero()`，PCB 槽立即变 FREE。V 页改读 ring 的最新退出摘要，不再依赖墓碑。

## 二、P3.1 验收记录

QEMU 实测（本构建 `kernel.bin` 42,792 字节，BSS 结束 `0x8C140`，96 扇区 / 49,152 字节窗口）：

- `V` 页 PCB 表：`userA` PID 4 / AS 1 / READY；`userB` PID 5 / AS 2 / READY；`userC` PID 6 / `FAULT` / `SIG11`；`userD` PID 7 / AS 4 / READY；`userF` PID 8 / `GUARD` / `SIG11`；`userE` PID 9 / PPID 7 / `SIG` / `SIG8`。
- VMA 摘要：A/B 的 code RX `0x400000`、data RW `0x401000`、guard `0x402000`、stack RW `0x403000`、control R `0x404000`、heap RW `0x405000`，`brk 0x406000`。
- A/B 的 heap 验收：`brk 0x406000`、`heap poke 1`、`peek 0x48454C50`、`guard poke 0`；越界 `brk(0x500000)` 返回 `0xFFFFFFFF`。
- D 第一轮：`fork 9`、`wait 9`、`status 7`，页面 `WAIT OK 7 / COW OK`；D 写 `PAPA`，E1 写 `CHLD` 后 `exit(7)`，父读回 `PAPA` 后写 `COW`。
- D 第二轮：`fork2 9`、`wait9`、`st 80000008`、`SIG OK`；E2 先写 `SIGF` 到 COW 数据页，再执行 `1/0` 触发 `#DE`，父进程拿到 `0x80000008`。
- 信号面板：`#DE 1 pid 9 eip 00400206 sig 8 SIGFPE | SIGCHLD 2 pend 00000000`。`SIGCHLD 2` 来自 E1 与 E2 两次子进程退出；父进程两次 wait 都消费了 pending，因此当前 `pend 0`。
- `#PF count 3`：面板显示 `pid6 cr2 000B8000 err 00000007 count 3`；C 与 F 都被 SIGSEGV 终止，A/B 继续计数。COW 行 `forks 2 shared 8 live 2 breaks 4` 中的 `breaks` 包含内核 `copyout` 的拆分，不能把 `breaks 4` 直接当作 4 次 COW `#PF`。
- COW 行：第一轮 `forks 2 shared 8 live 2 breaks 4 last AS4 old 00115000 -> 00118000`；第二次启动 V 后累计为 `forks 4 shared 16 live 2 breaks 9 last AS11 old 00119000 -> 0011B000`。
- `PHYS PAGES used/total`：两轮都为 `20/255`；`int 0x80 traps` 第一轮 1,080,064，第二轮 2,208,997；`last CS 0000001B`。
- 再按 `V` 停止后回机械臂，机械臂 q 值正常；再按 `V` 重新出现 A/B/C/D/F/E，ASID 从 8 起、PID 仍复用 4-9，`PHYS PAGES` 仍为 `20/255`，没有 ZOMBIE/PID/页泄漏。
- `K` 页：独立启动后直接按 `K`，显示 `fault count 1`、`EIP 000837C1`、`CR2 00400000`、`ERR 00000002`、`CR3 00010000`、`kernel image 0x00080000..0x0008E200`；按 `R` 回主画面，机械臂继续更新。
- 若先跑完整 V 再按 `K`，K 页显示 `fault count 6`：V 页自身记录 3 次，V 停止路径额外产生 2 次用户 `#PF`（尚未逐条归因），再加 K 探针 1 次。K 页的 count 是累计值，不是单次 probe 次数。

## 三、P3.2 用户 handler 与 signal frame

### 3.1 最小动作表

- `struct process` 增加 `sigactions[PROC_NSIG]`，每项保存 `handler/mask/flags`；`handler=0` 是默认终止，`handler=1` 是忽略，其他值必须是当前地址空间内可读的用户 VA。
- `sigaction(sig,handler,mask)` 只接受 `1..31`；mask 存低 31 位，当前只随 frame 保存/恢复，不做阻塞。
- `fork` 复制父进程的 `sigactions` 与 `sig_mask`，不复制 pending；子进程 `sig_handled` 从 0 开始。
- 同步异常分发先查 handler；没有 handler、handler 非法、frame 写入失败时才退回 P3.1 的默认终止。

### 3.2 signal frame 布局

`frame_addr = (frame->user_esp - 64) & ~3`，必须落在 stack VMA `0x403000..0x404000` 且可写。低地址到高地址：

| 偏移 | 内容 |
| --- | --- |
| `+0` | `sigreturn_trampoline` 的用户 VA（handler 的 `ret` 目标） |
| `+4` | `eax,ebx,ecx,edx,esi,edi,ebp` |
| `+32` | `eip,cs,eflags,user_esp,ss` |
| `+52` | `sig,old_mask,magic(0x53494746)` |

投递时 `frame->eax=sig`、`frame->ebx=frame_addr+4`、`frame->eip=handler`、`frame->user_esp=frame_addr`；`exception_common` 的 `RESTORE_CTX` 弹出 GPR 后 `iret` 进 handler。

### 3.3 `#DE` 返回点与 `sigreturn`

- CPU 对 divide error 保存的 EIP 指向 faulting `div/idiv` 本身。`process_signal_deliver()` 对 `#DE` 做最小 `F6/F7` 解码（opcode + ModRM + SIB/位移），把保存的 `eip` 前移到下一条指令；解码失败则退回默认终止。
- `sigreturn` 的入口是 frame 第一个槽：handler 用 `ret` 进入 `user_sigreturn_trampoline`，执行 `eax=12 int 0x80`。此时 `irq_frame.user_esp` 指向保存的 GPR 区，`process_sigreturn_current()` 读回 60 字节 frame，校验 magic、CS/SS RPL3、恢复 EIP 与栈范围，再写回 GPR/iret 字段。
- `sigreturn` 恢复 `old_mask`；handler 可以通过 `ebx` 指向的 frame 修改保存的 EIP（`sigreturn` 以 frame 内容为准）。

### 3.4 系统调用与构建

- `eax=11`：`sigaction(sig,handler,mask)`，参数 `ebx/ecx/edx`；成功返回 0，失败 `0xFFFFFFFF`。
- `eax=12`：`sigreturn()`；成功用恢复后的 frame 返回，失败 `0xFFFFFFFF`。
- `loader.asm` 不需要新增 stub：`exception_common` 与 `int80_stub` 都已把 C 返回的 `struct irq_frame *` 写回 `esp`，`RESTORE_CTX` 直接消费改写后的帧。

### 3.5 第二次 fork 的 COW 继承修复

`address_space_clone()` 原来只保留 `PAGE_PRESENT|PAGE_USER`，对“已经是 COW”的页第二次 fork 会丢掉 `PAGE_COW`，把可写页退化成只读页。P3.2 改为：

- `share_writable = (pte & (PAGE_RW|PAGE_COW)) != 0 || control`；
- `flags = pte & (PAGE_PRESENT|PAGE_USER|PAGE_COW)`，共享时再补 `PAGE_COW`。

这样 D 第一轮 fork 后仍处 COW 的栈页，在第二轮 fork 后仍是 COW；内核写 signal frame 时能正常拆页，handler 也能使用该栈。

### 3.6 fork 子任务起跑与 lane 创建让出

第二次 fork 暴露出一个调度平局：子任务 `task_create_common()` 继承父任务的 `vruntime`，父进程进入 `wait` 轮询后，调度器会一再选回父任务，子任务永远轮不到，D lane 停在 `fork2` 之后。修复是在 `task_fork_user()` 里把新子任务的 `vruntime` 置 0，保证它至少先跑一次、完成自己的退出路径。

`user_demo_start()` 连续创建 5 条 lane 时也会长时间占住 render 任务。每建完一条 lane 调一次 `task_yield()`，让新 READY 的用户任务先获得一次调度机会，再继续创建下一条；失败按 `task_yield` 错误走统一失败屏。

## 四、P3.2 验收记录

> 注：以下为 P3.2 历史构建记录（当时 sig 轮用 `exit(9)`）；当前 sig 轮已加入 EFLAGS 白名单验收，改为 `in al,0x60` -> `#GP -> SIGSEGV(11)`，父 wait 得到 `0x8000000B`。

QEMU 实测（本构建 `kernel.bin` 44,392 字节，BSS 结束 `0x8D3C0`，96 扇区 / 49,152 字节窗口）：

- `V` 页 PCB：`userD` PID 7 / AS 4 / READY；`userE` PID 8 / PPID 7 / EXIT 9 / `userE`；handler 子进程没有再变成 `SIG8` 墓碑。
- `D fork2 8 wait 8 st 00000009 HAND OK`；`sig_ok` 是 `"HAND"`，不是 P3.1 的 `"SIG!"`。
- 信号面板：`#DE 1 pid 8 eip 0040021B sig 8 SIGFPE hdl 1 chld 2 pend 00000000`；`hdl 1` 证明 `SIGFPE` handler 被调用一次。
- `eip 0040021B` 是 faulting `div ecx` 的地址；返回后子进程执行 `0x40021D` 的 `cmp [0x401054],1`，确认 handler 计数为 1，再 `exit(9)`。
- COW 行 `forks 2 shared 8 live 2 breaks 5 last 4 old 00118000 -> 0011B000`；多出的 `breaks` 包含 signal frame 写入用户栈时的 COW 拆分。
- `PHYS PAGES used/total` 为 `26/255`，没有因为 signal frame 或 handler 泄漏页；`int 0x80 traps` 和 `last CS 0000001B` 正常。
- 再按 `V` 停止后回机械臂；没有 ZOMBIE/PID/页泄漏。

## 五、P4.2 用户态 exec 与 argv/env

### 语义

`exec` 只替换当前进程的用户地址空间和用户镜像，PID、PPID、`task_struct` 槽、内核栈、调度权重和父进程关系都不变。它不创建新进程，也不走 `fork` 的复制路径。P4.2 在 P4.1 的 AS 替换之上，增加了参数从旧用户空间到新用户栈的迁移。

- 入口：`process_exec_current(struct irq_frame *frame, uint32_t image_id, uint32_t argv, uint32_t envp)`，系统调用为 `eax=13`、`ebx=image_id`、`ecx=argv`、`edx=envp`。P4.2 只接受 `image_id==1`；其他值返回 `0xFFFFFFFF`。
- 前置校验：当前必须是 CPL3、`PROC_LIVE`、持有非空 `space`，且 `current_task` 与 `self` 一致。
- 参数解析：在旧 AS 仍有效时调用 `proc_exec_parse(self->space, argv, envp, &args)`。`argv` 和 `envp` 都是用户态 `char *` 数组，必须以 NULL 结尾；最多 `PROC_EXEC_MAX_VEC=4` 项，每串最多 `PROC_EXEC_STRING_MAX=32` 字节（31 字符 + NUL）。指针或字符串不可读、缺少 NULL、超过 4 项或超过长度上限都直接返回 -1，不分配新 AS。
- 新 AS：`address_space_create_user(user_exec_start, user_exec_end - user_exec_start)` 从 255 页池分配 PD/PT/code/data/stack/control；失败时旧 AS、旧帧和 `image_id` 都不动，返回 -1。
- 新栈：`proc_exec_build_stack()` 先算 `string_bytes = Σ(strlen+1)`，再按 `strings_base=(0x404000-string_bytes)&~3`、`envp_addr=strings_base-env_words`、`argv_addr=envp_addr-argv_words`、`esp=argv_addr-4` 布局，顺序为 `argc, argv[], NULL, envp[], NULL, 字符串区`。2 项参数 / 2 项环境时 `strings_base=0x403FE4`、`envp_addr=0x403FD8`、`argv_addr=0x403FCC`、`esp=0x403FC8`。字符串和指针数组都通过 `address_space_copyout()` 写入；超出一页或越界返回 -1，并释放新 AS。
- 切换：`cli` 下 `address_space_switch(new_space)` 写 CR3，`task_set_space(current_task, new_space)` 更新任务持有的 AS 指针，`self->space = new_space`；旧 AS 在所有引用切走后 `address_space_release()`。
- 信号状态：`proc_reset_signals(self)` 清空 `sigactions[32]`、`sig_mask`、`pending` 和 `sig_handled`。exec 后 handler 表不继承。
- iret 帧：`eax/ebx/ecx/edx/esi/edi/ebp=0`，`eip=0x400000`、`cs=0x1B`、`eflags=0x202`、`user_esp=new_esp`、`ss=0x23`；`fs/ds/es` 保持用户数据段。
- 元数据：`image_id=1`、`exec_argc=argc`、`exec_envc=envc` 写入 PCB；`fork` 让子进程继承三字段；P10 前 `reap` 保留在墓碑，P10 后写入 exit ring。`process_image_id(pid)` 和 `process_exec_counts(pid)` 先查活 PCB，再回退同 PID 的最新 ring，避免 PID 复用后旧记录覆盖新镜像。
- 失败原子性：解析、AS 分配、栈构造任一步失败都只释放新 AS，旧 AS、旧帧、旧 `image_id` 和旧参数计数全部保持；成功后才更新 PCB 和帧。

### 镜像

`user/exec/exec.asm` 是第二个固定链接在 `0x400000` 的 flat 镜像，由 `Makefile` 用 `nasm -f elf32` 汇编成 `build/user/exec.o` 并链进内核；运行时不读盘。镜像开头：

1. `eax=5 getpid`，把 PID 写到 `0x401000`。
2. 把 `0x45584543`（`"EXEC"`）写到 `0x401004`。
3. 把当前 `esp` 写到 `0x401008`，证明入口栈已重置。
4. 从 `[esp]` 读 `argc` 写到 `0x40100C`，从 `[esp+16]` 读 `envc` 写到 `0x401014`。
5. 逐字节校验 `argv[0]=alpha`、`argv[1]=beta`、`argv[2]=NULL`；再校验 `envp[0]=MODE=p42`、`envp[1]=LEVEL=2`、`envp[2]=NULL`。校验用寄存器先加载再比较，保留 `argc` 在 `eax` 供后续 `lea esi,[esp+eax*4+8]` 计算 envp 起点。
6. 全部匹配才把 `0x41525647`（`"ARGV"`）写到 `0x401018`、`0x454E5650`（`"ENVP"`）写到 `0x40101C`，`eax=2 yield` 300 次给 V 页观察窗口，最后 `eax=3 exit(10)`。
7. 任一校验失败写 `0x424144`（`"BAD"`）到两个验收字，并以唯一失败码退出：20 argc、21 argv0、22 argv1、23 envc、24 env0、25 env1。QEMU 的 wait status 可直接定位失败块。

D 第三轮由父进程 `fork` 出子进程；子进程准备静态数组 `exec_argv = {0x400312("alpha"), 0x400318("beta"), 0}`、`exec_envp = {0x40031D("MODE=p42"), 0x400326("LEVEL=2"), 0}`，并按镜像基址重定位成 `0x4002FA/0x400306` 后调用 `eax=13, ebx=1, ecx=argv, edx=envp`。父进程把 child pid、wait status、wait 返回值和 `EXEC/BAD` 验收字写到 D 页。

### 验收

QEMU 实测（P4.2 clean 构建 `kernel.bin` 47,304 字节，BSS `0x8B8E0..0x8E0E0`，96 扇区 / 49,152 字节窗口）：

> 注：本节为 P4.2 历史构建记录，sig 轮当时仍是 `exit(9)`。当前 sig 轮已改为 `in al,0x60` -> `#GP -> SIGSEGV(11)`，父 wait 得到 `0x8000000B`。

- P4.2 历史构建中 `D fork2 8 wait 8 st 00000009 HAND OK` 仍成立，说明 exec 没有破坏前两轮状态。
- `P4 exec 8 wait 8 st 0000000A img 1 EXEC OK arg 2 env 2`：子进程 PID 8 不变；exec 镜像 `image_id=1`；退出码 10 被父进程 `wait` 回收；`arg/env` 计数来自 `process_exec_counts(pid)`。
- 内核调试构建的串口日志曾输出 `P42 argc=2 env=2 a0=alpha e0=MODE=p42` 与 `P42S p0=alpha p1=beta e0=MODE=p42`，证明解析结果和新栈指针指向的字符串一致；该临时输出已在最终构建前移除。
- PCB `userE PID 8 PPID 7 EXIT 10`：wait 回收后 AS 已释放；P4.2 当时 `image_id=1` 保留在墓碑，P10 后改为 exit ring 摘要。
- 信号面板 `#DE 1 pid 8 eip 004002A6 sig 8 SIGFPE hdl 1 chld 3 pend 00000000`：第三轮 fork/exec 后 P3.2 的 handler 计数仍可见。`exception_info.handled` 在投递成功时快照，避免 PID 8 旧进程槽被清掉后按 PID 重查变成 0。
- COW `forks 3 shared 12 live 2 breaks 6 last AS4 old 0011B000 -> 0011C000`；`PHYS PAGES 20/255`；`int 0x80 traps` 持续增长，`last CS 0000001B`。
- 再按 `V` 停止后回机械臂；没有 ZOMBIE/PID/页泄漏。

## 六、P4.3 每进程 fd 与匿名 pipe

### 背景：P4.2 exec 参数（已完成）

- `exec(image_id, argv, envp)` 已把字符串复制到新用户栈，按 SysV 布局写 `argc/argv/envp`；P4.2 的真实 QEMU 验收为 `st 0000000A img 1 EXEC OK arg 2 env 2`。
- PID、AS 替换、信号重置和旧 AS 失败保护语义保持不变。

### 语义

- **fd 归属**：`kernel/proc/fd/fd.c` 是每进程 fd 表的唯一 owner。PCB 内嵌 `struct proc_fd_table fds`，`PROC_FD_MAX=8`；fd 0/1 明确预留给后续 console，`PROC_FD_FIRST=2`，匿名 pipe 从 2 起分配。每槽只保存 `pipe *` 和 `kind`（`CLOSED/PIPE_READ/PIPE_WRITE`）。
- **fork**：`process_fork()` 调 `proc_fd_table_copy()` 逐槽复制，并对每个非空端点 `pipe_acquire(p,write_end)`；复制失败时释放已建立的 pipe 引用、AS、栈和 PID，不留下半张表。父子两端都关闭后对象才回池。
- **exec**：`process_exec_current()` 只替换 AS、镜像、入口栈和信号状态，不调用 `proc_fd_table_close_all()`，也不改 fd 表。因此 exec 前后 fd 编号和 pipe 端点保持不变。
- **exit/terminate/reap**：`process_exit_current()`、`process_terminate_current()` 和 `process_reap()` 都先 `proc_fd_table_close_all()`；`proc_zero()` 也先关闭再初始化。这样正常退出、信号终止、父进程回收和 PCB 槽复用都不会漏掉 `pipe_release()`。
- **pipe 对象**：`kernel/ipc/pipe/pipe.c` 固定 `PIPE_MAX=4` 个对象、每对象 `PIPE_CAPACITY=64` 字节环形缓冲；维护 `head/tail/count` 和 `refs/readers/writers`。`pipe_create()` 只从 `used==0` 的槽取对象；`pipe_acquire()` 加总引用和端点计数；`pipe_release()` 减端点与总引用，`refs==0` 时清空并立即回池。
- **非阻塞 I/O**：`pipe_read()` 在缓冲为空且仍有写端时返回 `-1`，写端全关时返回 `0`；`pipe_write()` 在无读端或剩余容量不足时返回 `-1`；成功都返回字节数。实现没有等待队列，也不睡眠。
- **系统调用**：`eax=14 pipe(ebx=用户 u32[2])` 选两个空槽，写回读/写 fd；`eax=15 read(ebx=fd,ecx=用户缓冲,edx=长度)`；`eax=16 write(...)`；`eax=17 close(ebx=fd)`。失败统一 `-1`。用户范围校验和 `copyin/copyout` 都在 fd 模块内完成：read 最多 64 字节，write 超过 64 字节直接拒绝，坏指针不进入 pipe。
- **镜像 2**：`user/exec-pipe/exec_pipe.asm` 固定链接 `0x400000`，由 `Makefile` 汇编成 `build/user/exec_pipe.o` 并链进内核。它从 `argv={"pipe","writer","FD=3"}` 解析 fd，校验 `argc=3`、三个字符串，然后向该 fd 写 4 字节 `PIPE`，成功 `exit(12)`；失败码 26 argc、27 argv0、28 argv1、29 argv2、30 fd、31 write。
- **D 第四轮**：父 `pipe()` 得到 fd 2 读 / fd 3 写；`fork` 后父关闭 fd 3，子关闭继承的 fd 2 后 `exec(2)`。exec 不触碰 fd 表，新镜像继续持有 fd 3；它写 `PIPE` 后 `exit(12)`。父 `wait` 得到 12，从 fd 2 读 4 字节并校验 `0x45505049`，再关闭 fd 2；V 页写 `P4.3 pipe 8 wait 8 st 0000000C fd 2>3 r4 PIPE OK`，两端释放后 `pipe obj 0`。
- **双 exec 证据的确定性**：P4.2 与 P4.3 的子进程都复用 PID 8，不能用“当前最大 `image_id`”稳定区分两行。P4.2 当时在 PCB 里加 `PROC_REAP_HISTORY=2` 的 `reaped[2]`，由 `process_wait()` 回收前保存；P10 改为 `process_reap()` 写全局 exit ring，`process_reaped_exec(parent_pid,slot,...)` 按 `ppid` 取该父进程最近两次退出，slot 1 最新、slot 0 次新。固定 4 槽下，D lane 后续 spawn/thread 的 wait 会把 P4.2/P4.3 挤出，因此现在不再保证这两行固定可见。

### 验收

QEMU 实测（P4.3 final clean 构建 `kernel.bin` 50,760 字节，BSS `0x8C660..0x8F2E0`，104 扇区 / 53,248 字节窗口，`AEVUM_KERNEL_END=0x8F400`）：

- 同一帧同时出现 `P4 exec 8 wait 8 st 0000000A img 1 EXEC OK arg 2 env 2` 与 `P4.3 pipe 8 wait 8 st 0000000C fd 2>3 r4 PIPE OK`，说明 P4.2 的参数证据和 P4.3 的 fd 证据互不覆盖。
- `fd 2>3` 是父进程分配的真实槽位；`r4` 是父从 fd 2 读回的 4 字节；`PIPE OK` 表示 payload 校验为 `0x45505049`。执行顺序为 pipe -> fork -> 父 close 写端 -> 子 close 读端 -> 子 exec(2) -> 子写 `PIPE` -> 子 exit(12) -> 父 wait 12 -> 父 read 4 -> 父 close 读端。
- `pipe obj 0`：父子端点全部关闭后对象回池；`PHYS PAGES 20/255` 与停止前一致，没有 ZOMBIE/PID/页/fd/pipe 泄漏。
- `int 0x80 traps` 持续增长，`last CS 0000001B`，说明 pipe/read/write/close 都从真实 CPL3 系统调用门进入。
- 再按 `V` 停止后回机械臂，再按 `V` 重建：仍是 `20/255`、`pipe obj 0`、P4.2/P4.3 两行一致；V 停止→重启→再跑一轮也保持同样结果，证明 fd/pipe 引用、AS、PID 和进程历史都随新一轮清场。
- 取证说明：`screendump` 在 `-display none` / 无持续 VNC 客户端时可能读到旧显示 surface；验收以 QEMU monitor `pmemsave 0xB8000 4000 "/tmp/vga.bin"` 读到的 guest VGA 文本缓冲为准，再用等宽字体渲染成截图。稳定文本为 `PHYS PAGES used/total 20 /255`、两行 P4/P4.3 证据、`pipe obj 0`。

## 七、P4.4 console fd 0/1

### 语义

- **设备归属**：`drivers/console/console.c` 是 console 字符设备的唯一 owner；它只维护输入队列、输出行缓存、COM1 镜像和统计，不直接抢 VGA 布局。X 页渲染器只读 `console_line()`，VGA 写者仍是 `vga.c`。
- **fd 0**：`proc_fd_console_open()` 在新用户进程创建成功后安装 `CONSOLE_READ`；`read(0)` 从 16 字节 US ASCII 环形队列取数据，非阻塞，空队列返回 `-1`，有数据返回 1..len。输入源仍是 render 的 `keyboard_poll()`：X 页把非 `X` 的 scancode set 1 交给 `console_input_push()`，支持左右 Shift，release/未知键忽略。
- **fd 1**：同一入口安装 `CONSOLE_WRITE`；`write(1)` 最多 `CONSOLE_WRITE_MAX=64` 字节，追加到 8×64 行缓存，并逐字节 `uart_write()` 镜像 COM1。原始 ASCII 位于 VGA 差量帧之间，桌面 bridge 按 `A5 5A` 重新同步。
- **fork/exec/close**：`fork` 复制整张 fd 表；pipe 端点 `pipe_acquire()`，console 端点直接继承；`exec` 保留 fd 表；`close`、exit、terminate、reap 都只清本进程句柄。`proc_fd_entry_close()` 只对 pipe kind 调 `pipe_release()`，console 没有 pipe 指针，不能走 pipe 释放路径。
- **共享边界**：console 是全局字符设备，没有进程私有副本，也没有前台焦点；所有持 fd0 的进程竞争同一条输入队列，所有持 fd1 的进程写同一行缓存和 COM1。`close` 只关闭调用者的句柄；只要另一个进程仍持有端点，console 对象继续工作。
- **X 页演示**：mode 4 用户进程先 `fork`。父进程关闭自己的 fd0/fd1，验证 `read(0)=-1`、`write(1)=-1`，设置 `CON!` 后保持存活；子进程继续用继承端点循环读 fd0，读到按键后写 `CON:<key>` 和 `FD01 OK`，再 `exit(14)`。父进程不 `wait`，避免在 X 页里再引入一轮 `yield` 轮询；`wait` 语义已由 P4.3 的 D 第四轮覆盖。页面用 `out 14` 与 `child EXIT 14` 判定子进程完成。

### 验收

QEMU 实测（P4.4 final clean 构建 `kernel.bin` 55,208 字节，BSS `0x8D7C0..0x906D4`，112 扇区 / 57,344 字节窗口，`AEVUM_KERNEL_END=0x90800`）：

- X 页首屏显示 `AEVUM / CONSOLE FD 0/1`，`pid 4 child 5`，父进程关闭 0/1 后 `close0 0 close1 0 r0 -1 w1 -1`。
- 发送 `a` 后同一帧变为 `scan 3 push 1 frames 1590`、`in 1 last a q 0 drop 0`、`out 14 uart 14`、`child EXIT 14`、`CLOSE OK`；输出区两行 `CON:a` 与 `FD01 OK`。
- COM1 原始日志中包含 `CON:a\nFD01 OK\n`，同时仍有 `A5 5A` 差量帧，说明 fd1 文本与桌面 VGA 协议共用 COM1 时没有破坏帧同步。
- 按 `X` 退出后回到机械臂主画面，再按 `X` 可重新进入并再次读键；页面帧计数持续增长，子进程 `out` 和输出行重置后重新建立。
- 取证同样使用 `pmemsave 0xB8000 4000` 读取 guest VGA 文本缓冲，再渲染成 PNG；串口日志用原始字节检查。

## 八、P5.1 槽池与动态内核栈

P5.1 把容量从 P4.4 的 10/8/8 提到 `TASK_MAX=16`、`PROC_MAX=12`、`AEVUM_AS_MAX=12`，并把原来 6 个固定用户内核栈改成 12 个 4KB 槽的位图池 `0x200000..0x20BFFF`（槽 0 顶 `0x201000`，槽 11 顶 `0x20C000`）。`kernel/task/stack/stack.c` 唯一持有位图；`kernel_stack_alloc()` 在创建/fork/kthread 时取槽，`kernel_stack_free()` 在失败路径、`process_reap()` 和 `task_reap_kthread()` 归还，分配与释放都整槽清零，避免旧中断帧穿透到下一个进程。P8 起该池同时服务用户进程/线程和动态 kthread，静态 control/render/idle 仍用固定栈。

`Y` 页让父进程连续 fork 8 个子进程并全部保持 LIVE，页面同时显示 `task 12/16`、`proc 9/12`、`AS 9/12`、`kstack 9/12`、`live 9`、`root 4`、`children 8/8`、`POOL OK` 和 12 行槽表；PID 4..12 对应栈顶 `0x201000..0x209000`。按 `Y` 停止后父 `exit(16)`、子 `exit(17)`，procs 前 9 槽 PID 归零；再次按 `Y` 仍得到 9/12/12/12，并复用 PID 4..12 与同一批栈顶，证明槽位、地址空间和 4KB 栈都完成回收与复用。

P5.1 clean 构建 `kernel.bin=57,768`，SHA256 `16EC038ED0F9F0A236C44DDD370B62323D181AE1616D94D4DE3C78E34015042B`；`boot.bin=512`，`D9A70CE2062C369AA0F08BDF6E98906E6D38F75FF10878F22FB6988B39ADB6ED`；`disk.img=1,474,560`，`85CAC1864BCB80B378EC93966855348B5E7F748DCBA5BD36D342DDC2FEC49970`。`AEVUM_KERNEL_END` 当时为 `0x92000`。

## 九、P5.2 V 页分页与观测面

### 9.1 UI 状态与绘制分离

P5.2 新增 `include/app/user/page.h` 与 `app/user/page/page.c`，由 page 模块唯一持有 `page_mode`、`page_slot`、`page_first`；`USER_PAGE_COUNT=4`、`USER_PAGE_ROWS=10`。`app/arm/app/app.c` 在 `user_live` 时把扫描码交给 `user_page_key()`，不再在 arm app 内散落翻页逻辑。

键位：`Tab`（`0x0F`）循环切页，数字 `1..4`（`0x02..0x05`）直达 `SLOTS/TREE/ADDRESS/FD+SIG`，`Up/Down`（`0x48/0x50`）移选中槽，`PgUp/PgDn`（`0x49/0x51`）整窗滚 10 槽，`Home/End`（`0x47/0x4F`）跳首尾；`keyboard_poll()` 的 `0xE0` 前缀由 page 模块吞掉，下一帧的方向键实际码才生效。空槽详情仍显示 `EMPTY` 与池统计。

渲染拆成 `render.c`（公共标题、页签、slot/pid/page 状态、底栏与页面分派）、`draw.c/.h`（统一 `put_dec/put_hex`、进程状态名/颜色、VMA kind 名、fd kind 名）、`slots.c`（10 行窗口覆盖 12 槽，选中槽含 KSTACK/CR3/BRK/VMA、image/argc/envc/switches/ticks、信号、children/WAITER、池统计）、`tree.c`（按 PPID 递归，根 `R0`、子节点 `+depth`，`CH` 子进程数、`W` ZOMBIE 子进程数，visited 防环）、`address.c`（6 条 VMA 的 START/END/FLAGS 与真实 PTE R/W 探针，COW/PHYS、信号、exec/reap 历史、REAP0/1、COW last、children/WAITER，底部 P3/P4 验收）、`fd.c`（8 个 fd 槽逐项 kind/open、fd 打开数、pipe 端点数、信号、最近异常、最近 `#PF`、pipe 对象数、children/WAITER）。

### 9.2 只读观测 API

- `include/kernel/proc/fd.h` 新增 `struct proc_fd_info { int used; u32 kind; }` 与 `proc_fd_snapshot(...)`；`kernel/proc/fd/fd.c` 逐 fd 返回 kind，不暴露 pipe 指针。
- `include/kernel/proc.h` 新增 `struct proc_fd_info` 前向声明、`process_slot_space(int slot)`、`process_slot_fd_info(int slot,int fd,...)`；`kernel/proc/process.c` 按 PCB 槽直接取 AS/fd，DEAD/FREE 槽返回空。
- 保留 `process_slot_used()` 原语义（只数 LIVE/ZOMBIE）；`V` 页的 `POOL proc` 显式统计 `live+zomb+dead`。P10 后回收槽直接 FREE，`dead` 固定为 0。

### 9.3 ZOMBIE 观察窗口

为让 ZOMBIE 在 `V` 页稳定可观察，`user/ring3/ring3.asm` 在 D lane 父进程 `wait` 前增加基于 `0x4010D0` 的 yield 间隔，最终值 262144。子进程 `userE` 退出后保持 ZOMBIE 数秒，父 `userD` 随后仍执行原 wait/COW 验收；这个改动只影响 D lane 时序，不改变 wait 结果。

### 9.4 QEMU 验收

clean 构建 `kernel.bin=64,872`、`boot.bin=512`、`disk.img=1,474,560`；kernel SHA256 `48B046EB73CB31C2378E1FBBC90C01C8812F8E62AF46883B4DABA427285664D8`，boot `D9A70CE2062C369AA0F08BDF6E98906E6D38F75FF10878F22FB6988B39ADB6ED`，disk `97379832264407B170E94BAE97F4422623E1CD34987DB23C0E85E086486E4E7C`。增量构建与 `make clean && make all` 的 kernel 哈希一致；`__bss_end=0x939F8`，`AEVUM_KERNEL_END=0x94000`。

- page 1 SLOTS：`slot 0 PID 4`、`window 1-10/12`、`SLOT 4 PID 8 PP 7 ST ZOMB TK ZOMB EX 7 ASID 5`、`POOL proc 6/12 live 3 zomb 1 dead 2 task 7/16 AS 4/12`。
- page 2 TREE：`roots 5 used 6/12 live 3 zomb 1 dead 2`；`PID 7 userD CH 1 W 1`，其下 `+1 PID 8 PP 7 ST ZOMB`。
- page 3 ADDRESS：`userA CR3 00100000 ASID 1 VMA 6`，6 条 VMA `00400000..00406000`，CODE `R-X PTE R-`、DATA/STACK/HEAP `RW- PTE RW`、GUARD `--- PTE --`、CTRL `R-- PTE R-`；`TEST wait OK cow OK hand OK exec OK pipe OK`。
- page 4 FD/SIG：fd0 `CONR kind 3`、fd1 `CONW kind 4`、fd2..7 closed，`OPEN fd 2/8`；`EXC #DE cnt 1 pid 8 eip 00400606 sig 8 SIGFPE hdl 1`；`#PF pid 7 eip 004002A4 cr2 00401080 err 00000007 count 8`。
- 滚动：`PgDn` 后 `window 3-12/12`，`SLOT 2..11` 全部出现；再 `Up` 两次选中槽 4，详情为 `TASK ZOMB ... AS CR3 0011A000 ASID 5`，窗口不变。

## 十、P5.3 100 轮 fork/wait 压测

### 10.1 落点与归属

P5.3 不新增页面：`S`（`0x1F`）复用 P5.1 的池页外壳，`pool_demo_start(int stress)` 仍是 `poolA/stressA` 创建、模式写入和首次 yield 的唯一入口，`stress ? 6u : 5u` 选择 ring3 mode 6 或 P5.1 mode 5。`pool_demo_is_stress()` 只供 `app/arm/app/app.c` 选择退出键（`S`/`Y`），页面仍由 `app/pool/render/render.c` 唯一绘制。

数据布局复用 P5.1 用户页，不新增结构体：`0x4010C0` 已完成轮次，`0x4010C4` 完成魔数 `POOL`，`0x4010C8` 只执行一次标记，`0x401100/0x401104/0x401108` 首 PID/末 PID/wait status。`pool_demo_child_count()` 在 stress 下返回 0..100，且跳过 8 项 PID 缓存循环；`pool_demo_child_pid(0/1)` 读首/末 PID。

### 10.2 ring3 校验

父进程 100 轮：`eax=6 fork`；子进程 `eax=3, ebx=7 exit(7)`；父进程以本轮返回子 PID 调 `eax=4 wait`，校验返回值等于子 PID、status 等于 7；首轮 PID 写 `0x401100`，后续必须与首轮相同。任一失败立即停在 `<100` 且不写魔数；全部通过才写 `0x4010C4="POOL"` 并保持存活。`S` 停止时父进程 `exit(18)`，由现有 `process_wait/reap/cleanup` 路径回收 fd、task 槽、AS、PID、内核栈和物理页。

### 10.3 构建预算

新增代码后首次构建 66,120B 超限。最终把 `Makefile` 的 C 目标加 `-ffunction-sections -fdata-sections`、链接加 `--gc-sections`，回收约 1.3KB 不可达代码；clean `kernel.bin=64,808`，余量 728B，`__bss_end=0x9395C`，`AEVUM_KERNEL_END=0x94000`。

### 10.4 QEMU 验收

两轮都从 fresh boot 的机械臂主画面按 `S` 进入，每轮等 `round 100/100` 与 `STRESS OK` 后按 `S` 停止、回主画面再启动下一轮：

- 第一轮（P5.3 当时）：`round 100/100 first 5 -> 5 live 1 state STRESS OK`，`PHYS 6/255 proc 1/12 AS 1/12 KSTK 1/12`，进程表 `PID 4 LIVE stressA`、`PID 5 DEAD userE`；ASID 1。P10 回收即清零后，同一压测页面只剩 `PID 4 LIVE stressA`，不再有 `PID 5 DEAD` 行；复测仍为 `round 100/100 first 5 -> 5 live 1 state STRESS OK`。
- 第二轮（P5.3 当时）：`round 100/100 first 5 -> 5 live 1 state STRESS OK`，`PHYS 6/255 proc 1/12 AS 1/12 KSTK 1/12`；ASID 102，首末 PID 仍为 5。
- 两轮间 PID、AS 槽、内核栈槽与物理页计数完全一致；ASID 变化只说明地址空间槽被重新分配后再次复用，没有累积。

## 十一、后续阶段

### P5：规模与可观测性

- P5.1 已完成：16/12/12 任务/进程/AS 槽位，12 个 4KB 用户内核栈位图池，`Y` 页 9 个 LIVE 进程与两轮槽位/栈复用。
- P5.2 已完成：`V` 页 4 页分页/滚动，进程树、ZOMBIE、waiters、VMA、信号、fd 全部可观察；clean `kernel.bin=64,872`，距 65,536 上限余 664 字节。
- P5.3 已完成：`S` 复用池页执行 100 轮 fork/wait，首末 PID 均为 5，两轮 `PHYS 6/255`、`proc/AS/KSTK 1/12`；clean `kernel.bin=64,808`，余量 728B。
- P6.0 已完成细节收口：`process_wait()` 对 `pid>0` 先校验直接子进程，非子进程或不存在立即返回 -1；`pid<=0` 等任意直接子进程。`proc_orphan_children()` 同时处理 LIVE 和 ZOMBIE 直接子进程，并记录最近一次 `from/to/children[]` 事件；V 页 TREE 增加 `ORPHAN` 两行，G 页 reparent 面板允许显示 4 个子进程并在超过 4 个时显示 `+N more`。clean `kernel.bin=64,488`，余量 1,048B。当前速度基线见 `PERFORMANCE.md`。
- P7.1 已完成最小线程组：D lane 的 worker TID 6 与进程 PID/主线程 TID 7 同组，共享计数器为 1，join 返回 0、status 0；V 页显示 `THREAD tid 6 join 0 shared 1 THRD` 和 `thr OK`。clean `kernel.bin=70,568`，上限 98,304B。
- P7.2 已完成线程 detach：第二个 worker 自 `thread_detach` 后退出，主线程 join 返回 -1；调度器延后回收 detached 任务槽/内核栈，页面显示 `det OK`。clean `kernel.bin=71,272`，`__bss_end=0x955BC`。
- P7.3 已完成主线程先退与参数矩阵：子进程主线程先 `thread_exit(0)`，worker 继续运行并 join 主 TID，确认 status 0 后作为最后线程 `exit(7)`；父进程 wait 得到 7。join/detach 的 0、-1、self、不存在 TID 全部返回 -1，页面显示 `main OK arg OK`。clean `kernel.bin=72,040`，`__bss_end=0x9587C`。
- P7.4 已完成主线程不 join 的整组回收：子进程主线程创建 A/B 两个 worker 后只写退出标记并 `thread_exit(0)`，A 退出 5，B join A 得到 status 5 后作为最后线程 `exit(7)`；父 wait 得到 7，`process_reap()` 回收整组任务槽。页面显示 `grp OK`。clean `kernel.bin=72,744`，`__bss_end=0x95B3C`。
- P7.5 已完成阻塞 wait/join：父在子进程仍 LIVE 时 `wait` 进入 BLOCKED；子主线程 `thread_join` 先于 worker 退出阻塞；worker 退出 4、子写 `BLK5` 后退出 9；父被唤醒得到 status 9 并写 `WBLK`。页面显示 `blk OK`、`blk 7 /1`，`TEST` 全部 OK。clean `kernel.bin=73,992`，`__bss_start=0x92120`、`__bss_end=0x9601C`，`AEVUM_KERNEL_END=0x97000`。
- P8 已完成动态内核线程：control 启动时创建 `kping`，它拿到 TID 4 和栈池槽，yield 192 次后退出 5；control 在 join 上阻塞并被唤醒。页面显示 `kthr 4 s5 OK`，tasks dump 中 slot 3 与 TID 4 已归还，计数 `created=1 exited=1 reaped=1 join_blocks=1 join_wakes=1`。clean `kernel.bin=75,336`，`__bss_start=0x92660`、`__bss_end=0x9669C`，`AEVUM_KERNEL_END=0x97000`。
- P9 已完成未 join kthread 的 grace 兜底：`kping` 仍正常 join，另创建不 join 的 `korph`，它退出 6 后超过 100 tick 被调度器回收；页面 `kt 4 s5 a1 OK`，`reaped=2`、`auto_reaped=1`、`live=0`，动态栈水位回到创建前。clean `kernel.bin=77,160`，`__bss_start=0x92D80`、`__bss_end=0x96DFC`，`AEVUM_KERNEL_END=0x97000`。

### P7.1 最小线程组（Linux 风格资源共享）

目标不是一次补齐 pthread，而是先建立 Linux “线程 = 共享资源组中的任务” 的最小模型：

- `struct process` 继续作为资源组，`pid` 是 TGID；`struct task_struct` 是调度实体，`pid` 是 TID，新增 `tgid`。进程的父子关系、`wait`、SIGCHLD 仍按 TGID 工作，线程不进入子进程表。
- `clone` 只接受 `CLONE_VM|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD`，即共享当前地址空间、fd 表和信号 handler 表；不声称支持 `CLONE_FS`，因为当前没有 cwd/root/umask 状态。
- 每个线程独立持有任务槽、TID、4KB 内核栈、用户栈和 FPU/SSE 现场；`task_create_thread_user()` 复用统一中断帧和 `task_create_common()`，只把初始 `eax` 设为 `arg`，并让新线程 `vruntime=0` 以尽快获得首轮调度。
- `thread_exit` 只结束当前任务。`process_thread_exit_current()` 在活线程数仍大于 1 时把当前任务置 ZOMBIE；只有最后一个活线程退出时才调用 `process_exit_current()`，让整个进程进入 ZOMBIE 并通知父进程。
- `thread_join` 只接受同组、非当前、已经 ZOMBIE 的 TID；轮询 `task_yield_wait()` 等待，复制 `exit_code` 到用户 status，再 `task_reap_thread()` 释放该线程的内核栈和 TID。
- `process_reap()` 不再只释放 leader，而是 `task_release_process_threads()` 释放整组所有任务槽和内核栈；`process_alive()` 改为“还有活线程”；`process_snapshot()` 优先返回非 ZOMBIE 线程并暴露 `tid/thread_count`。
- 多线程进程的 `exec` 第一版直接拒绝，避免其他线程继续持有旧 AS 指针；这是明确的临时边界，不是完整 Linux exec 语义。

当前 D lane 验收顺序：主线程 `brk(0x406000)` 后把 `0x405000..0x405FFF` 作为 worker 栈，调用 `clone(user_thread_entry, 0x406000, 0x00010D00, &shared_counter)`。worker 从 `eax` 取参数，对共享计数器加 1，`gettid` 写入 D 页，写完成标记后 `thread_exit(0)`；主线程等完成标记后 `thread_join(tid, &status)`，校验 join 返回 0、status 0、共享计数器 1，写 `0x54485244`（`THRD`）。

QEMU 实测（P7.1 clean 构建 `kernel.bin=70,568`，`__bss_end=0x952BC`，`AEVUM_KERNEL_END=0x96000`）：

- V 页 ADDRESS：`THREAD tid 6 join 0 shared 1 THRD`，`TASK READY` 行 `THR 1 TID 7`；`TEST wait OK cow OK hand OK exec OK pipe OK spawn OK thr OK`。
- 线程组进程 PID 7，主线程 TID 7，worker TID 6；join 后线程任务槽和内核栈已回收，所以进程只剩 `THR 1`。
- 共享计数器为 1、join status 为 0、join 返回值为 0，说明 worker 改的是同一 data 页，而不是 clone 出独立副本。

已知边界：只验证了正常 clone/exit/join；主线程先退、worker 继续、线程重复 join、join 自己、线程触发 `#PF/#DE`、多线程 exec 拒绝返回值和 `process_stop_all()` 的线程组停止语义尚未单独压测。`thread_shared` 抓屏为 join 后状态，未截到线程运行中的 `THR 2`。

### P7.2 thread_detach（自分离线程）

P7.2 把线程生命周期从“只能 join”扩到“可 detach”：

- 每个任务新增 `detached` 标志；`eax=23 thread_detach(ebx=tid)` 只接受同组 TID，成功返回 0，失败返回 -1；允许线程 detach 自己，也允许主线程 detach 其他 worker。
- `thread_join` 读到 `detached=1` 立即返回 -1，不再等待或复制 status；detached 线程的退出码不再被 join 消费。
- detached 线程退出仍先进入 ZOMBIE；`task_reap_detached()` 在调度器下一次切换时回收所有非 current 的 detached 僵尸任务，释放任务槽、TID 和内核栈。当前退出线程的栈不能被自己释放，所以必须等下一次切换。
- 最后一个活线程退出时仍走 `process_exit_current()`；detached 不会改变“最后线程退出才结束进程”的规则，也不会绕过父进程 `wait` 对 TGID 的回收。
- `task_release_process_threads()` 仍是线程组整体回收的兜底路径；已经被 `task_reap_detached()` 清掉的槽不会再被二次释放。

D lane 新增第二个 worker：它从 `eax` 取得共享计数器地址，调用 `gettid` 后执行 `thread_detach(self)`，写计数器、保存 detach 返回值、置完成标记，再 `thread_exit(0)`。主线程等待完成标记后调用 `thread_join(detached_tid, 0)`，必须得到 -1；同时校验 detach 返回值 0、计数器 1，写 `0x44544544`（`DETD`）。

QEMU 实测（P7.2 clean 构建 `kernel.bin=71,272`，`__bss_end=0x955BC`，`AEVUM_KERNEL_END=0x96000`）：

- V 页 `THREAD tid 6 join 0 shared 1 THRD det OK`；`TEST ... thr OK det OK`；`TASK READY` 行 `THR 1 TID 7`。
- joined worker TID 6 已由 join 回收；detached worker 自 detach 后 join 返回 -1，任务槽和内核栈由调度器延后回收；页面仍为 `THR 1`，没有留下 detached 僵尸槽。

### P7.3 主线程先退与非法参数矩阵

P7.3 不改线程创建语义，只验证并压实已有生命周期边界：

- D lane 在 detach worker 之后 fork 一个子进程。子进程主线程先 `gettid`，再 `clone` worker，写 `0x40119C=1` 后直接 `thread_exit(0)`；此时活线程数为 2，`process_thread_exit_current()` 只把主任务置 ZOMBIE，进程保持 LIVE。
- worker 从 clone 的 `eax` 收到主 TID，先校验自己的 `gettid` 不等于主 TID；看到退出标记后调用 `thread_join(main_tid, &status)`。主线程已经 ZOMBIE，join 复制 status 0，并 `task_reap_thread()` 回收主任务槽与内核栈；worker 继续在共享 AS 上运行，写 `MAIN`。
- worker 作为最后活线程调用 `thread_exit(7)`，`task_process_live_threads(self)<=1` 才进入 `process_exit_current()`，进程转 ZOMBIE；父进程 `wait` 得到 7，写 `MTHR`。如果主线程退出时误结束整组，worker 不会运行，wait 只能得到 0。
- D 主线程在 fork 前校验 `thread_join(0/-1/self/99)` 与 `thread_detach(0/-1/99)` 全部返回 -1，写 `EDGE`；这些调用分别覆盖 `tid<=0`、`tid==current`、找不到同组任务三类拒绝路径。

QEMU 实测（P7.3 clean 构建 `kernel.bin=72,040`，`__bss_start=0x91980`、`__bss_end=0x9587C`，`AEVUM_KERNEL_END=0x96000`）：

- V 页 `THREAD tid 6 join 0 shared 1 ok THRD det OK main OK arg OK`；`TEST ... thr OK det OK`；`TASK READY` 行 `THR 1 TID 7`。
- P7.3 子进程父 wait 返回子 PID、status 7，说明主线程先退后 worker 确实继续执行并 join 了主线程；`EDGE` 与 `MTHR` 同时为 OK。

### P7.4 主线程不 join 与整组回收

P7.4 把线程组回收的最后一条路径补齐：主线程不等待 worker，也不被任何线程 join，最终由最后活线程触发进程退出，再由父进程 `wait` 一次回收整组。

- D lane 在 P7.3 成功后 fork 一个子进程。子进程主线程 `gettid`，然后 `clone` worker A 和 worker B；两个 worker 不等主线程 join，主线程只写 `0x4011D4` 退出标记并 `thread_exit(0)`。此时组内还有 3 个活线程，`process_thread_exit_current()` 只把主任务置 ZOMBIE，进程保持 LIVE。
- worker A 看到标记后直接 `thread_exit(5)`，不 join 任何人；此时组内仍有 worker B 和主 ZOMBIE 两个任务（主线程已是 ZOMBIE，不计活线程），worker B 成为最后活线程。
- worker B 看到标记后调用 `thread_join(A_tid, &status)`，校验 join 返回 0、status 5，写 `0x4011E4=GRP4`；随后调用 `thread_exit(7)`。因为 `task_process_live_threads(self)<=1`，它进入 `process_exit_current()`，进程转 ZOMBIE 并通知父进程。
- 父进程 `wait` 得到子 PID、status 7，写 `0x4011F8=MGRP`；随后 `process_reap()` 调 `task_release_process_threads()` 释放整组所有任务槽、TID 和内核栈，包括从未被 join 的主 ZOMBIE。页面 `grp OK` 读的是 `MGRP`。
- 等待轮询从 `task_yield()` 改为 `task_yield_wait()`：普通 yield 仍不记 vruntime，只有 `process_wait()` 与 `thread_join` 的轮询先记 `WEIGHT_QUANTUM / weight` 再切走。此前 `wait` 轮询不记账，D 以最低 vruntime 反复抢占，spawn 子进程被饿死；全量给所有 yield 记账又会把 D 的 26 万次 yield 计入 vruntime，反而使 D 长期得不到 CPU。P7.4 当时按“只记等待轮询”折中，QEMU 已验证 spawn 与 P7.4 都能推进；P7.5 已改为真正阻塞，普通 yield 和阻塞等待都不再需要为“空转公平”记账。
- `process_snapshot()` 在 `has_task` 分支改用 `task_info.stack_top`，避免主线程被 join 后展示可能过期的 `process->stack_top`。P7.4 的主线程没有被 join，但这一口径仍用于同一组任务快照。

QEMU 实测（P7.4 clean 构建 `kernel.bin=72,744`，`__bss_start=0x91C40`、`__bss_end=0x95B3C`，`AEVUM_KERNEL_END=0x96000`）：

- V 页 `THREAD tid 6 join 0 shared 1 ok THRD det OK main OK arg OK grp OK`；`TEST ... thr OK det OK`；`TASK READY` 行 `THR 1 TID 7`。
- 父 `wait` 返回子 PID、status 7；P7.4 子进程整组（主线程 + A + B）在 tasks 表里全部消失，只剩父 lane 的 PID 7 与常驻任务，证明未 join 的主 ZOMBIE 也被 `process_reap()` 回收。
- `GRP4` 与 `MGRP` 同时为 OK，说明 A 的 status 5 被 B 正确读取，B 以 7 退出并被父进程观察。

### P7.5 阻塞 wait/join 与 lost wake 防护

P7.5 把 P7.4 的“等待轮询”替换成真正的睡眠/唤醒。关键不是把 `task_yield_wait()` 改名，而是让“重查条件”和“进入 BLOCKED”成为不可分割的临界区：

- `task_block_until(ready, ctx)`：保存 flags 后 `cli`；调用 `ready(ctx)`。若条件已满足，恢复 flags 返回 0，不阻塞；否则把 `current_task->state` 写成 `TASK_BLOCKED`、`sched_reason=SCHED_BLOCK`，再 `int $0x40`。从 `cli` 到 `int 0x40` 之间没有 PIT，也没有其他任务能运行，所以不会出现“最后一次检查没有 ZOMBIE，刚准备睡，子进程退出并唤醒，父进程仍然睡死”的 lost wake。被唤醒返回后恢复 flags，返回 1；当前任务不是 RUNNING 或 `sched_failed` 返回 -1。
- `process_wait()` 使用 `proc_wait_ready()`：出现可回收 ZOMBIE 子进程、指定 PID 已不是直接子进程、或已经没有子进程时返回 1；否则阻塞。`process_thread_join_current()` 使用 `proc_join_ready()`：目标 TID 不存在、已 detached、或已 ZOMBIE 时返回 1。
- 唤醒点放在调度器而不是退出函数：`task_schedule_irq()` 在 `prev->state == TASK_ZOMBIE`、`fpu_save(prev->fpu_state)` 之后、`task_reap()` 之前调用 `process_notify_task_zombie(prev->proc)`。此时目标任务已经不能再运行，等待者被唤醒后重查一定能看到 ZOMBIE；如果在 `process_thread_exit_current()` 提前唤醒，目标任务还可能处于 RUNNING，等待者会再次阻塞，形成 lost wake。
- `process_notify_task_zombie()` 先 `task_wake_process(proc)` 唤醒同组所有 `TASK_BLOCKED` 任务，供 `thread_join` 使用；若 `proc->state == PROC_ZOMBIE` 且 `ppid>0`，再找父进程并唤醒父进程组，供 `wait` 使用。
- 全局 `wait_block_total / wait_wake_total / join_block_total / join_wake_total` 只统计 wait/join 的实际阻塞与唤醒，不含 idle 的 `task_block`；`process_block_stats()` 导出。V 页 `blk` 行显示 `wait_blocks / join_blocks`，`blk OK` 同时要求 `WBLK`、四个计数非零。

D lane 的 P7.5 轮次在 P7.4 成功后执行：

- 父 `fork` 子进程后立刻 `wait`，此时子进程仍 LIVE，父必须进入 BLOCKED。
- 子进程主线程 `gettid` 后 `clone` worker，立刻 `thread_join(worker)`；worker 尚未运行或仍在等 `0x401208=1`，join 必须进入 BLOCKED。
- worker 看到启动标记后执行 1024 次 `yield`，再 `thread_exit(4)`；子主线程 join 得到 status 4，写 `0x40121C=BLK5`，再 `thread_exit(9)`。
- 父 `wait` 被唤醒后得到子 PID、status 9，写 `0x40122C=WBLK`；页面 `blk OK` 读 `WBLK`，并检查 wait/join 的阻塞与唤醒计数。

QEMU 实测（P7.5 clean 构建 `kernel.bin=73,992`，`__bss_start=0x92120`、`__bss_end=0x9601C`，`AEVUM_KERNEL_END=0x97000`）：

- V 页 `THREAD tid 6 join 0 shared 1 ok THRD det OK main OK arg OK grp OK`；`TEST wait OK cow OK hand OK exec OK pipe OK spawn OK thr OK det OK blk OK`；`EXEC ... THR 1 TID 7 blk 7 /1`。
- `blk 7 /1` 表示 7 次 wait 阻塞和 1 次 join 阻塞；`wait_wakes` 与 `join_wakes` 均非零，否则 `blk OK` 不会成立。
- P7.5 子进程先以 status 9 成为 ZOMBIE，父随后被唤醒并 `process_reap()`；tasks 表只剩 control/render/idle/userA/userB/userD 六个任务槽，P7.5 子进程的主线程与 worker 全部消失。
- P7.4 的 `grp OK` 路径在 P7.5 构建下仍通过，说明阻塞改造没有破坏整组回收。

### P8 动态内核线程

P8 的“动态”不是换一个任务名字，而是把静态内核任务没有的三件事交给运行时：

- 任务槽和 TID 在 `kthread_create()` 时从 `TASK_MAX/PID_MAX` 池分配，不是启动时 `task_create()` 固定占位。
- 内核栈从 `kernel_stack_alloc()` 的 12 槽 4KB 池取得；静态 control/render/idle 继续使用 `AEVUM_STACK_P1/P2/IDLE` 固定栈，不进入这条路径。
- 退出后不立即消失：`kthread_exit(code)` 把当前任务置 ZOMBIE，`task_reap()` 明确跳过它；优先由另一个内核任务 `kthread_join(tid,&status)` 读到退出码后回收，无人 join 时由 P9 的 grace 兜底回收。

入口参数通过 `task_create_kernel_arg()` 的 `kernel_entry/kernel_arg` 字段保存，再由 `task_kernel_arg_entry()` trampoline 在 ring0 调用。没有给初始中断帧塞参数寄存器，也没有复用用户线程的 `eax` 约定。

join 复用 P7.5 的 lost wake 防线：

- joiner 先写 `kthread_wait_tid=tid`，再进 `task_block_until()`；`kthread_join_ready()` 在 `cli` 窗口内重查目标是否已 ZOMBIE。
- 调度器只在 `prev->state == TASK_ZOMBIE`、`prev->kthread` 为真时调用 `task_wake_kthread_waiters(prev->pid)`，按等待 TID 唤醒 joiner；提前唤醒会让等待者重查后再次睡死。
- `kthread_join()` 读出 `exit_code` 后调 `task_reap_kthread()`，先 `kernel_stack_free(stack_top)`，再 `pid_free`，最后 `task_zero`；`task_zero` 现在也清 `kthread/kthread_wait_tid/zombie_ticks/kernel_entry/kernel_arg`。唤醒 joiner 时不清 `kthread_wait_tid`，只有 `task_reap_kthread()` 成功后才清，避免兜底 reaper 抢在 joiner 前收掉目标。

P8 的内核自测由 control 在启动时执行一次：

- `kthread_create("kping", kthread_demo_entry, &steps, 0)` 得到 TID 4；`kping` 是优先级 0，control 是 3，所以 control 在 `kthread_join` 上一定先进入 BLOCKED，不会让目标在 join 前跑完。
- `kping` yield 192 次，`steps` 递增后 `kthread_exit(5)`；control 被唤醒，join 返回 status 5。
- P8 当时 `kthread_demo_ok` 同时要求 status 5、join 前/后 `kernel_stack_used()` 相等、`join_blocks>0`、`reaped==1`；主页面显示 `kthr 4 s5 OK`。P9 把同一用例扩展为 `kt 4 s5 a1 OK`。
- P8 当时 tasks dump 只剩 control/render/idle 三个槽，slot 3 清零，TID 4 已归还；kthread 计数 `created=1 exited=1 reaped=1 join_blocks=1 join_wakes=1 failed=0`。

QEMU 实测（P8 clean 构建 `kernel.bin=75,336`，`__bss_start=0x92660`、`__bss_end=0x9669C`，`AEVUM_KERNEL_END=0x97000`）：

- 主页面右下 `kthr 4 s5 OK`；`TASK SCHED P3/31` 表示 PID 池只占 control/render/idle 三个。
- P8 当时 `tasks` 数组 16×100 字节：slot 0 control `pid=1 state=RUNNING kthread=0 stack=0x200000`，slot 1 render `pid=2 state=READY stack=0xA000`，slot 2 idle `pid=3 state=READY stack=0xB000`；slot 3 已全零，TID 4 不在 `pid_map`。
- 这说明页面上的 `kthr 4` 不是渲染层伪造的计数：TID 4 确实在运行时被分配，又确实在 join 后消失。

### P9 未 join kthread 的 grace 兜底

P9 只补一个泄漏口：`kthread_exit()` 后没有人 `kthread_join()` 的 ZOMBIE 不再永久占住任务槽、TID 和 4KB 动态栈。

- `task_struct` 增加 `u32 zombie_ticks`；任务在 `SCHED_EXIT` 转 ZOMBIE 时写 `tick_total`，`task_zero()` 清零。
- `kthread.c` 定义 `KTHREAD_ZOMBIE_GRACE_TICKS=100u`。100Hz PIT 下是 1 秒，给 `kthread_create()` 返回 TID 后的创建者留出调用 `kthread_join()` 的窗口。
- 调度器在 `task_reap_detached()` 后、`process_reap_orphans()` 前调用 `kthread_reap_unjoined()`；它把 `task_tick_total()` 和 grace 传给 `task_reap_unjoined_kthread()`。
- `task_reap_unjoined_kthread(now, grace)` 只扫描 `TASK_ZOMBIE && kthread`，跳过 `current_task` 和 `now - zombie_ticks < grace` 的目标；再扫全部非 UNUSED 任务，只要任一 `kthread_wait_tid == target->pid` 就跳过，保证有人正在 join 时绝不抢收。
- 无人等待且过 grace 时，依次 `kernel_stack_free(stack_top)`、`pid_free(pid)`、`task_zero()`，返回回收数量。`kthread_reap_unjoined()` 把数量同时累加到 `reaped_total` 和 `auto_reaped_total`，`live = created - reaped` 仍守恒。
- `task_wake_kthread_waiters()` 只把 joiner 置 READY，不在此处清 `kthread_wait_tid`；`kthread_join()` 在 `task_reap_kthread()` 成功后才清，失败路径也清。否则“已唤醒但还没取走退出码”的 joiner 可能被兜底 reaper 抢先，join 返回 -1。
- 策略边界：grace 过后才来 join 的调用者得到 -1。这不是 join 超时，而是“没有人等在 grace 内”的自动回收；正常 join 仍先拿退出码并回收，不走兜底。

P9 的内核自测仍由 control 启动时执行一次：

- 保留 `kping` 的 join 用例：TID 4、192 次 yield、退出 5；control 在 `task_block_until()` 上实际阻塞。
- 新增 `korph`：只 yield 8 次，然后 `kthread_exit(6)`，故意不 join。
- control 等 140 tick（大于 100 tick grace），再检查 `status==5`、`kernel_stack_used()` 回到创建前、`join_blocks>0`、`reaped==2`、`auto_reaped==1`、`live==0`。
- 主页面右下显示 `kt 4 s5 a1 OK`：`s5` 证明正常 join 没被抢，`a1` 证明兜底路径真的回收了 1 个 kthread，`OK` 是上述整组断言的结果。

QEMU 实测（P9 clean 构建 `kernel.bin=77,160`，`__bss_start=0x92D80`、`__bss_end=0x96DFC`，`AEVUM_KERNEL_END=0x97000`）：

- 串口首帧仍为 `a5 5a 01`，没有 triple fault；主页面右下 `kt 4 s5 a1 OK`，右侧 `TASK SCHED P3/31`。
- `kping` 仍拿到 TID 4 并退出 5；`korph` 退出 6 后先以 ZOMBIE 占住第 5 个 TID/任务槽，超过 100 tick 后被调度器回收。页面 `a1` 是 `stats.auto_reaped`，`s5` 是 join 读到的退出码。
- 这次抓屏没有重新展开 tasks 数组；动态栈是否归还由 `kernel_stack_used()` 前后相等和 `live==0` 的页面断言覆盖，TID/任务槽归还由 `stats.reaped==2` 覆盖。

### P10 删除进程描述符

P10 把 `process_reap()` 从“保留 DEAD 墓碑”改成“保存摘要后清零 PCB”。目标不是删除历史，而是让进程表槽、PID、AS、fd 和任务槽在 wait 回收后全部可复用，同时 V 页仍能读到最近退出记录。

- `struct process` 删除每进程 `reaped[2]`，`proc_zero()` 不再清墓碑字段；`process_reap()` 依次释放线程组、fd、AS、PID，然后调用 `proc_exit_push()`，最后 `proc_zero()`。回收后 `state=PROC_FREE`，`pid/ppid/space/stack_top/signals/fds` 全部归零。
- 新增全局 `exit_ring[PROC_EXIT_HISTORY=4]`，每槽保存 `seq/pid/ppid/exit_code/term_sig/image_id/argc/envc/comm`。`proc_exit_push()` 只复制摘要，不保留任何指针；`process_exit_snapshot(index)` 供 V 页读最新记录。
- `process_reaped_exec(parent_pid, slot)` 改为按 `ppid` 从 ring 找该父进程最近两次回收：slot 1 是最新，slot 0 是次新。`process_image_id()` / `process_exec_counts()` 先查活 PCB，再回退到同 PID 的最新 ring 记录。`proc_reusable_child_pid()` 也从 ring 取该父进程最近退出的子 PID。
- `proc_exit_nth(pid, ppid, nth)` 用 `pid/ppid` 双过滤；`process_wait()` 不再写父进程的 `reaped[]`，退出摘要统一由 `process_reap()` 写入，避免 wait、cleanup、orphan reaper 三条路径各写一份。
- 边界：ring 只保留全局最近 4 条退出，D lane 后续 spawn/thread 轮次会把更早的 P4.2/P4.3 记录挤出；`REAP0/REAP1` 现在表示“该父进程最近两次”，不再保证固定是 P4.2/P4.3。这是固定内存预算下的取舍，不是回收遗漏。

P10 不新增独立内核自测，验收复用 D lane 的真实 fork/exit/wait 序列和 P9 的 kthread 回归：

- 回收前 V 页 slot 4 是 `PID 8 / ZOMB / userE`；父 wait 后同一槽变 `FREE`，`POOL proc 3/12 live 3 zomb 0 dead 0`，没有 DEAD 墓碑残留。
- `SLOT` 页底部 `exit 8 st 9` 来自 exit ring；`ADDRESS` 页选中 PID 7 时 `REAP0/REAP1` 仍返回 `PID 8` 的两条历史，证明 PCB 清零后父进程历史没有丢。
- 主页面右下仍为 `kt 4 s5 a1 OK`，P9 的 join/grace 兜底没有回归。

QEMU 实测（P10 clean 构建 `kernel.bin=77,544`，`__bss_start=0x92F00`、`__bss_end=0x96EBC`，`AEVUM_KERNEL_END=0x97000`）：

- 串口首帧 `a5 5a 01 20...`，没有 triple fault。
- `kernel.bin` 距 98,304B 上限余量 20,760B；BSS 距 `0x97000` 余量 324B。
- `POOL proc 3/12`、`dead 0` 和 slot 4 `FREE` 是本轮 PCB 真正清零的直接证据；`exit 8 st 9` 是 ring 仍保留退出摘要的直接证据。

## 十二、P3.1/P3.2/P4.1/P4.2/P4.3/P4.4/P5.1/P5.2/P5.3/P6.0/P7.0/P7.1/P7.2/P7.3/P7.4/P7.5/P8/P9/P10/P11.1/P11.2/P11.3/P11.4/P11.5 边界与已知取舍

- P7.4 期间 `wait` / `join` 仍是 `task_yield_wait()` 轮询；P7.5 已改为 `task_block_until()` 的真正阻塞。P6.0 的参数语义保持不变：`pid>0` 必须先是当前进程的直接子进程，否则立即返回 -1；`pid<=0` 等任意直接子进程。P11.1 已补 `wait_timeout` 与 `sleep`，P11.2 已补 fork/clone 优先级继承；P11.7 已补 `wait`/`wait_timeout` 的 EINTR；仍没有完整 `WNOHANG` 语义和 `setpriority` 权限组/进程组语义。
- `proc_orphan_children()` 现在把 LIVE 和 ZOMBIE 的直接子进程都改成 `ppid=0`，并写一份全局最近事件；ZOMBIE 子进程仍由 `process_reap_orphans()` 回收。事件只是 V 页只读快照，不改变调度或回收顺序。
- G 页 reparent 面板从“最多 3 个子进程”改为 4 个；`child_count > 4` 时在第 13 行显示 `+N more`，`children` 计数仍显示总数，列表只放前 4 个。
- V 页 TREE 的 `ORPHAN` 行占第 20/21 行，树节点上限从第 21 行收到第 19 行；第 22 行仍是 TREE 统计，第 23/24 行仍是公共底栏。当前用户 demo 没有“父进程先退出、子进程继续存活”的 lane，所以 TREE 页默认显示 `ORPHAN none yet`；事件路径已由 `process_terminate_current()` / `process_exit_current()` 的真实退出路径调用，不是渲染层伪造。
- 当前速度基线（QEMU TCG，非实时）：100 Hz PIT 是硬控制节拍上限；CPU 页 4.14 秒窗口内 `SWITCHES +129,890`（约 31.4k/s）、`PREEMPTIONS +384`（约 92.8/s），control/render/idle 仍是 50/38/12；监视器建立后 69 ms 的首帧采样已有完整机械臂画面。详见 `PERFORMANCE.md`。
- P5.2 的 `V` 页固定 4 页，原第 5 页 `DEMO` 因 `kernel.bin` 超过当时 65,536B 上限被删除，旧证据压缩进 `ADDRESS` 页。P10 clean 构建为 77,544B、上限 98,304B、余量 20,760B；`--gc-sections` 已回收不可达代码，但新增页面或长文案前仍必须先算体积。P10 的 BSS 只剩 324B，下一阶段不能再随手加静态大数组。
- `V` 页的页面状态是单个静态实例（`page_mode/page_slot/page_first`），四页共享同一个选中槽；`process_slot_space()` / `process_slot_fd_info()` 是只读快照，没有 seqlock，单核下仍可能在 PIT 切换窗口看到半更新字段，已知取舍是“可观察面优先、不做事务化快照”。
- `PgDn` 把选中槽带到槽 10/11 后，空槽详情只显示 `EMPTY` 和池统计；要回到有内容槽需 `Up` 或 `Home`，这是当前交互语义，不是滚动丢失。
- P5.3 没有新增持久对象、页面或第二套计数；只复用 P5.1 池页与用户数据槽，压测状态由 ring3 写、页面只读。`S` 与 `Y` 共用同一池页外壳，二者互斥，不能同时运行。

- P7.1 线程组只做最小闭环：`clone` 只支持 `VM/FILES/SIGHAND/THREAD`，不支持 `CLONE_FS`、TLS、futex 或 per-thread signal pending；P11.2 已让 clone 继承当前线程优先级；P7.5 起 `thread_join` 走 `task_block_until()` 阻塞，不再用 `task_yield_wait()` 轮询。线程故障默认会通过 `process_terminate_current()` 终止整个线程组，目前只按代码路径设计，尚未做 worker 触发 `#PF/#DE` 的边界测试。
- P7.2 的 `thread_detach` 只是生命周期控制：没有 detach 时仍必须 join；detached 线程的退出码不可再读取；`task_reap_detached()` 依赖下一次调度事件，不会在 `thread_exit` 返回前释放当前栈。
- P7.3 已覆盖 join/detach 的 0、-1、self、不存在 TID，但未覆盖“跨线程组 join 一个真实存在的 TID”、detach 一个已 ZOMBIE 的线程、以及主线程 detach 自己后退出；这些仍由同组 `proc` 校验和 detached 延后回收兜底，尚未做成独立断言。
- P7.4 已覆盖主线程 ZOMBIE 留在组内、由最后线程退出触发 `process_reap()` 整组释放的变体，并确认 tasks 表里该子进程整组任务槽全部消失。未覆盖：worker B 不 join A、A 先 exit 5 但仍以 ZOMBIE 留在组内直到整组回收；detached worker 故障终止整组；以及主线程 ZOMBIE 被单独 detach。
- P7.5 已覆盖 `wait` 与 `thread_join` 的“目标仍 LIVE 时阻塞、随后被唤醒”正向路径，并用全局计数证明阻塞与唤醒都发生。P11.7 已覆盖等待期间收到 pending 信号后的 EINTR（返回 -3），但只验证 SIGCHLD，不覆盖 `kill()` 注入、handler 投递、`SA_RESTART` 或 per-thread pending。未覆盖：`wait`/`join` 超时、多个父/子/线程同时等待同一目标、以及目标在唤醒后再次变成 LIVE（PID/TID 复用）的竞态；当前依赖 `ready()` 在外层重查后走完整扫描或错误返回。
- P8 的 kthread 只做单创建者、单 joiner 最小闭环：支持 create/exit/self/join/stats，不支持 detach、超时、取消、优先级继承或 kthread 之间组成线程组；未 join 的 kthread ZOMBIE 已由 P9 的 100 tick grace 兜底回收，但晚于 grace 才 join 会得到 -1。`kthread_create` 只允许 ring0 任务调用，用户态没有入口；kthread 不创建 PCB、不进入 process 家族回收路径。未做多等待者、TID 复用竞态和高频创建/销毁压力测试。
- P9 clean 构建为 77,160B、上限 98,304B、余量 21,144B；`__bss_start=0x92D80`、`__bss_end=0x96DFC`，BSS 距 `AEVUM_KERNEL_END=0x97000` 仅 516B。每个任务槽从 P8 的 100B 增至 104B（`task_struct` 新增 `zombie_ticks`），16 槽共增加 64B；继续加内核数据结构前必须先核算 BSS 和镜像体积。
- P9 只验证“单创建者、无 joiner”的自动回收：多 joiner 等同一 TID、join 超时/取消、TID 复用竞态、kthread 故障终止、worker 池和高频创建/销毁仍未覆盖。`task_reap_unjoined_kthread()` 每轮调度扫 16 个任务槽，没有做单独延迟测量；`task_struct` 的 `zombie_ticks` 只用于计龄，不参与优先级或调度排序。
- P10 的 exit ring 是全局固定 4 槽，不按父进程或 PID 分桶；高并发 fork/wait 时早期退出摘要会被覆盖，V 页 `REAP0/REAP1` 只保证“最近两次”，不保证任意历史。ring 不做事务化快照，单核 PIT 窗口内 `process_exit_snapshot()` 与 `process_reap()` 并发时可能读到前一条 `seq` 的部分字段；当前接受“可观察面优先”。PCB 清零后 `process_snapshot()` 对该槽返回 0，V 页不再显示 DEAD 行；信号死因改由 ring 的最新生效记录保留。
- P11.4 只做单核 idle：没有 SMP/APIC timer、没有 tickless、没有多级 idle，也没有 idle 进入/退出延迟和唤醒源统计；I 键探针靠 control/render 主动 block 制造窗口，不是通用的“全系统自然空闲”检测。`task_pick_next()` 仍线性扫描 16 槽，idle 是否被选中只看本轮 READY 集合，不做负载预测或历史份额。C 页 `IDLE hlt` 是 idle 循环执行 `sti; hlt` 的次数，不是 PIT tick 总数。
- P11.5 只做固定 4 tick 的单核片：片长不按优先级缩放，高优先级只改 `vruntime` 权重与长期份额，不延长单次连续运行上限；没有动态片、剩余片继承、抢占阈值、调度延迟统计。`task_yield()` 视为主动放弃剩余片，`task_pick_next()` 会给下一个任务重置整片，所以协作式 control/render 正常负载下 C 页 `EXP` 为 0 是预期结果；片到期证据必须用不让出的 CPU-bound duel 或 idle 探针。`EXP` 是片到期次数，`PREEMPTIONS` 是实际换了任务的次数，片到期后仍选回同一任务时只增 `EXP` 不增 `PREEMPTIONS`。P11.5 当时等待队列仍是广播、不是 FIFO，仍没有 EINTR；P11.6 已补 ticket FIFO 与定向唤醒，P11.7 已补 EINTR，poll/select、等待延迟统计仍留后续。
- P11.10 RT-1 第一刀只做最小 RT 类＋唤醒抢占：`task_struct.rt` 是单个布尔标记，没有 RT 优先级队列、位图、CBS/预算、deadline 检查或 RT throttling；`need_resched` 是全局 32 位标记，不在任务对象上做抢占请求合并。`task_note_wake()` 只处理“当前 RUNNING 且目标已 READY”的唤醒，不做跨 CPU、IPI、嵌套 IRQ 或 IRQ-off 边界；`task_pick_next()` 的 RT 选择仍是 16 槽线性扫描。RT 任务虽然优先选中，但仍使用 4 tick 片，靠控制任务每周期 `task_sleep_ticks()` 主动阻塞来让出 CPU，不是通用 RT 调度。PIT 保持 100Hz；1kHz PIT 实测在 TCG 宿主上抖动更大，因此不采用，1ms 伺服仍需 APIC/HPET one-shot。宿主墙钟门槛通过 `run-rt-host.ps1` 把 Windows 定时器分辨率提到 0.5ms；整机暂停样本仍由 `HOST_INVALID` 拒绝。
- P7.1 的多线程 `exec` 采取拒绝策略，不杀其他线程；长期是“拒绝”还是“exec 杀死同组其他线程”尚未定。线程 TID 与进程 TGID 共用 `PID_MAX=31`，且各占一个任务槽和 4KB 内核栈，`PROC_MAX=12/TASK_MAX=16/KSTACK=12` 下多线程会快速消耗容量。

- P3.2 已有用户 handler、signal frame 和 `sigreturn`；P4.1 已有内嵌 flat 镜像 `exec`、PID/任务槽保留、AS 替换和信号重置；P4.2 已有 `argv/envp` 解析、字符串迁移、SysV 初始栈和 `exec_argc/exec_envc` 元数据；P4.3 已有每进程 fd 表、匿名 pipe、`pipe/read/write/close` 和 exec 后 fd 保留；P4.4 已有全局 console fd 0/1、fork 继承、close 边界和 VGA/COM1 双写。仍没有 ELF loader、文件系统/路径 `open`、console 会话/前台焦点、`kill()`、信号排队、真正阻塞的 mask、`SA_SIGINFO`/`SA_RESTART` 等 POSIX 语义。
- `sig_mask` 只随 frame 保存/恢复，不阻止信号投递；handler 执行期间同一信号仍可能再次进入。
- `#DE` 解码只覆盖 `F6/F7` 的 `div/idiv` group，且只处理可读的用户代码字节；其他同步异常把原 EIP 存入 frame，handler 若直接 `ret` 会回到 faulting 指令，需要自行修改 frame 的 `eip`。
- `SIG_IGN` 只对可安全前移的 `#DE` 和保存 EIP 已指向下一条的 `#BP` 生效；`#UD/#GP` 的忽略会退回默认终止，避免死循环。
- `#PF` 仍由 `page_fault.c` 独占，`exception.c` 不安装 14 号门；两者只在“用户不可恢复故障最终按 SIGSEGV 终止”这一语义上对齐。
- COW 拆分后如果旧页引用已降到 1，当前实现仍会复制一次；这是为了保持“拆分函数只做复制”的最小语义，后续可按引用计数改成原地恢复 RW。
- 第二次 fork 的 COW 继承修复只保证已有 COW 页不退化；没有改变 code 页只读共享、data/stack/heap/control 走 COW 的边界。
- `fork` 的 code 页只读共享，不参与 COW；data/stack/heap 和 control 走 COW。
- A/B/C/D/F 由 render 内核任务通过 `process_create_user()` 创建；E1/E2/E3/E4 是用户父进程 `fork` 创建的进程。
- `family.c` 只维护内核任务树，用户进程树由 `process.c` 维护；`G` 页和 `V` 页是两套树。
- `exec` 只接受内嵌镜像 1/2，不读盘、不解析 ELF；`argv/envp` 最多 4 项、每串最多 31 字符，必须有 NULL 结尾。fd 表只接匿名 pipe，pipe 池固定 4 个对象、每对象 64 字节且非阻塞；没有文件系统、路径 `open` 或 console fd 0/1。用户堆已有 brk 和按需零填，但不是完整 `mmap`。
- exec 的参数解析、新 AS 分配或新栈构造失败时返回 -1，旧 AS、旧帧和 `image_id` 都不动；成功后旧 AS 已释放，不再保留旧页。`exec` 不改变 PID/PPID/父进程 notify 关系。
- 非探针内核 trap 仍是终止性诊断；用户态 `#PF` 与 `#DE/#UD/#GP` 已分发，但 CPL0 的 `#DE/#UD/#GP` 没有 fixup，直接停机。
- VGA BIOS 影子 ROM 位于 `0xC0000..0xFFFFF`，物理池必须避开；当前池选在 `0x100000..0x1FEFFF`，不与内核、VGA、任务栈重叠。

P3.1 的目标是让“同步异常 -> 致命信号 -> ZOMBIE 墓碑 -> 父进程 wait status + SIGCHLD”这条默认动作链路先成立；P3.2 的目标是让用户 handler 接管同步异常并在 `sigreturn` 后继续原指令；P4.1 的目标是在不换 PID/任务槽的前提下，把当前进程从 ring3 镜像切到 exec 镜像并释放旧 AS；P4.2 进一步让 `argv/envp` 跨过 exec 并落在新用户栈；P4.3 在不引入文件系统的前提下，让 fd 表随 fork 复制、随 exec 保留、随 exit 关闭，并用匿名 pipe 验证父子进程数据通路。五条链路当前都已成立并有 QEMU 证据。

## 十一、P11.1 定时阻塞与 P11.2 优先级生命周期

P11.1 在不改调度器单核结构的前提下，给 `TASK_BLOCKED` 增加一个可选的 PIT 到期点。这样 `wait` 不再只能永久阻塞，用户态也能用 tick 做粗粒度睡眠。

- `struct task_struct` 在 `kthread_wait_tid` 后新增 `u32 wake_tick`。值为 0 表示普通阻塞，不参与定时扫描；非 0 表示绝对 tick deadline。实测 `sizeof(struct task_struct)=0x6C=108B`，`TASK_MAX=16` 共 1,728B；BSS 总量 `0x3FFC`。
- `task_block_until_timeout(ready,ctx,ticks)` 在进入时固定 `deadline=tick_total+ticks`，`ticks` 上限 `0x7FFFFFFF`；在 `pushf; cli` 窗口内循环：先 `ready(ctx)`，条件满足返回 0；再 `(int)(tick_total-deadline)>=0`，到期返回 1；否则写 `TASK_BLOCKED`、`wake_tick=deadline`、`SCHED_BLOCK` 后 `int $0x40`。虚假唤醒不会重置 deadline，条件始终优先于超时。
- `task_schedule_irq()` 的 IRQ0 分支在 `tick_total++` 后、任务记账前调用 `task_wake_expired(tick_total)`：扫描所有 `TASK_BLOCKED && wake_tick` 任务，用有符号差防 32 位回绕，到期改 `READY`、清 `wake_tick`、`timeout_wake_total++`。
- 所有正常唤醒路径（`task_wake()`、`task_wake_process()`、`task_wake_kthread_waiters()`、`task_set_current_state()` 的非 RUNNING 转换）都清 `wake_tick`，避免旧 deadline 把后续普通阻塞提前唤醒。
- `task_sleep_ticks(ticks)` 不查询条件，直接走超时阻塞；`ticks=0` 立即返回 0。`task_timer_stats()` 导出 `sleep_block_total / sleep_wake_total / timeout_wake_total`，C 页显示 `SLEEP b <blocks> w <wakes> tmo <timeouts>`。
- `process_wait_timeout(pid,user_status,ticks)` 与 `process_wait()` 共用 `process_wait_common()`：先扫描 ZOMBIE 并 `process_reap()`，没有可回收子进程时才进入超时阻塞。返回子 PID 表示成功，`0` 表示超时，`-1` 表示参数/状态错误；`ticks=0` 等价一次非阻塞轮询。
- 超时不会移除子进程：慢子进程仍在 `sleep` 时第一次 `wait_timeout(5)` 返回 0，父进程随后用 `wait_timeout(50)` 仍能拿到同一子 PID 和 status 7；第二次 wait 证明“条件满足优先于超时”。快子进程 `sleep(1)` 后 exit(9)，`wait_timeout(20)` 直接拿到 PID/9。
- ABI：`eax=24 sleep(ebx=ticks)` 返回 0/-1；`eax=25 wait_timeout(ebx=pid, ecx=user_status, edx=ticks)` 返回子 PID/0/-1。`ticks` 是 PIT tick；当前 PIT 100Hz，所以 1 tick = 10ms。
- D lane 顺序：P7.5 阻塞验收写 `WBLK` 后进入 timer 轮；先 fork 慢子并做 5 tick 超时，再 50 tick 回收；再 fork 快子做 20 tick 回收。全部通过写 `0x401250="TMR1"`，V 页 ADDRESS 显示 `tmr OK`。
- 构建：clean `kernel.bin=78,536`、上限 98,304、余量 29,768B；`__bss_start=0x932E0`、`__bss_end=0x972DC`；`AEVUM_KERNEL_END` 修正为 `0x98000`（boot 实际读 192 扇区到 `0x98000`），BSS 余量 3,364B。`struct task_struct` 从 104B 增至 108B，16 槽 +64B；`.text=0x113A0`、`.rodata=0x1E38`、`.data=0xE8`、`.bss=0x3FFC`。
- QEMU：D 页 ADDRESS `tmr OK`、`CHILDREN live 0 zomb 0`、`blk 6 /1`；C 页 `SLEEP b 2 w 2 tmo 3`；P5.3 复测 `round 100/100 first 5 -> 5 live 1 state STRESS OK`、`PHYS 6/255`；主页面 `kt 4 s5 a1 OK`；串口无 fault/panic。
- 边界：超时目前只按 PIT tick，不是高精度时钟；P11.7 已补 EINTR，但 `wait_timeout` 仍未处理完整 POSIX 语义，`ticks=0` 是非阻塞轮询但不是 `WNOHANG` 返回值约定。`sleep` 现在可被 pending signal 提前打断并返回 -3；超时后不会自动杀子进程；多等待者同时等同一目标仍未覆盖。若继续加字段，BSS 余量足够但 `struct task_struct` 已到 120B，优先复用字段而不是扩静态数组。

### P11.2 优先级读写与 fork/clone 继承

P11.2 当时沿用了 `priority 0..3 -> weight 4..1` 的既有映射；这个映射把 priority 0 当成最低权重，和“0 最高”的文档相反。P11.9 已修正为 `8..1`，并把 control/render/idle 的创建优先级改为 0/1/3；P11.2 的 ABI、get/set 和 fork/clone 继承语义不变。

- `task_priority_get(tid)` 与 `task_priority_set(tid,priority)` 按 TID 操作；`tid=0` 表示当前任务。优先级范围 0..3，0 最高。get 成功返回 0..3，set 成功返回 0，参数/目标/状态错误返回 -1。
- `task_priority_set()` 在 `cli` 窗口内完成查找与写入；只改后续 PIT 记账权重，不重算历史 `vruntime`，避免反复 setpriority 清零累计虚拟时间刷调度优势。ZOMBIE 任务不接受 set；用户态只能改 `user` 任务，`setpriority(1,0)` 这类对 control 的请求返回 -1。
- `task_create_common()` 仍校验 0..3；`task_fork_user()` 从当前父任务取优先级，`task_create_thread_user()` 从当前线程取优先级。`process_clone_thread_current()` 删除原先被忽略的 `priority` 参数，clone 不再硬编码 1。
- ABI：`eax=26 getpriority(ebx=tid)` 返回 0..3/-1；`eax=27 setpriority(ebx=tid,ecx=priority)` 返回 0/-1。`tid` 是任务 TID，不是进程组 ID；对进程主线程用其 TID 即可。
- D lane 验收：timer 轮先读默认 1，set 3 后读回 3，set 4 返回 -1，set 1 内核任务返回 -1；fork 慢子后 `getpriority(child)==3`，父恢复 1 再跑原 timer 用例；P7.1 clone 前父线程设 2，clone 后 `getpriority(TID)==2`，join 后父恢复 1。全部通过写 `0x401260="PRI1"`，V 页 ADDRESS `TASK READY P1` 并显示 `pri OK`。
- 构建：clean `kernel.bin=79,016`、上限 98,304、余量 29,288B；`__bss_start=0x934C0`、`__bss_end=0x974BC`，BSS 余量 2,884B；`.text=0x11568`、`.rodata=0x1E3C`、`.data=0xE8`、`.bss=0x3FFC`。`sizeof(struct task_struct)` 仍为 108B，未新增 BSS 字段。
- ring3 仍受 4KB code VMA 限制：P11.2 验收加入后 `code_size` 一度到 4,168B，已把 48 条小立即数加载压成 `push byte/pop`，并把线程/组/压测轮的多条零初始化改为 `xor eax,eax` 后复用 `mov [addr],eax`，最终 `code_size=4,091B`，余量 5B。
- 边界：没有 `setpriority` 的权限组/进程组语义，用户可改任意 user 任务；没有 nice 值、没有优先级上限继承、没有 PI/futex；优先级变更不触发立即抢占，下一次 PIT 选择才生效。

## 十三、P11.3 对象等待队列与阻塞 I/O

P11.3 在不改 `read/write` 既有返回约定的前提下，把阻塞点从“任务自己轮询”提升为“对象等待队列 + 条件重查 + tick 超时”。旧 `eax=15 read` / `eax=16 write` 仍然是原来的非阻塞接口：pipe 空读且写端仍活着返回 -1，写端全关返回 0，pipe 满写返回 -1；需要等待的调用走新增的 `28/29`。

### 等待队列

- `include/kernel/task.h` 新增 `struct wait_queue { u8 wake_seq; }`。`wake_seq` 只用于唤醒序号/调试，不承担 FIFO 排队；原设计用 u32，clean build 时 BSS 越过 `AEVUM_KERNEL_END` 0x1C，缩成 u8 后回到预算内。
- `task_struct` 增加 `struct wait_queue *waitq`；`sizeof(struct task_struct)` 从 108B 增至 112B，16 槽多 64B。`waitq=0` 表示普通阻塞，不参与对象广播。
- `task_block_on(q, ready, ctx, ticks)` 在 `pushf; cli` 窗口内循环：先调 `ready(ctx)` 重查真实条件；条件满足返回 0；`ticks>0` 时再查绝对 deadline，到期返回 1；两者都不成立才写 `TASK_BLOCKED`、`wake_tick=deadline`、`waitq=q`，然后 `int $0x40` 让出。虚假唤醒只回到循环重查，不会重置 deadline。`ticks=0` 只查询一次，不置 BLOCKED。
- `wait_queue_wake_all(q)` 在关中断窗口内扫描 16 个任务槽，把 `state==TASK_BLOCKED && waitq==q` 的任务改 READY，并清 `wake_tick/waitq`；它只改状态，不直接切任务，真正的切换仍由调度器完成。没有等待者链表、没有 FIFO、没有优先级排序，因此唤醒是广播后由各等待者重查条件。
- `task_block_until_timeout()`、`task_wake_expired()`、`task_wake()`、`task_wake_process()`、`task_wake_kthread_waiters()`、`task_zero()` 都补了 `waitq` 清理，避免任务被普通唤醒后还挂在上一个对象的广播集合里。
- `task_io_stats(blocks,wakes,timeouts)` 只统计 `task_block_on` 路径；C 页显示 `IO b <blocks> w <wakes> tmo <timeouts>`，与 P11.1 的 `SLEEP` 统计分开。

### pipe 与 console

- `struct pipe` 增加 `read_wq/write_wq`，在 `pipe_create` 初始化。`pipe_read_block(p,buf,len,ticks)`：`ticks=0` 直接走原 `pipe_read()`；`ticks>0` 时若 `count==0 && writers>0` 就在 `read_wq` 上等，写端全关时立即按 EOF 返回 0。`pipe_write_block()`：容量不足且仍有读者时在 `write_wq` 上等，`readers==0` 立即返回 -1。
- `pipe_read()` 读出后 `wait_queue_wake_all(&p->write_wq)`；`pipe_write()` 写入后 `wait_queue_wake_all(&p->read_wq)`；`pipe_release()` 在最后一个写端关闭时唤醒读者、最后一个读端关闭时唤醒写者、最后引用释放时两个队列都广播。这样阻塞读者不会因写端退出而永久挂起。
- `console.c` 增加静态 `input_wq`；`console_input_push()` 每压入一个字节就广播，`console_read_block()` 在输入为空且 `ticks>0` 时等待，超时返回 -2。console 的输出路径没有阻塞语义，写 fd 1 仍是同步写 VGA/COM1。

### 用户 ABI 与 fd 层

- 新 ABI：`eax=28 read_block(ebx=fd, ecx=user_buf, edx=len, esi=ticks)`；`eax=29 write_block(...)`。成功返回字节数，pipe EOF 返回 0，参数/端点错误返回 -1，超时返回 -2。`ticks=0` 等价原非阻塞调用。
- `syscall.c` 的 case 28/29 把 `frame->esi` 作为 ticks 传入；`proc_fd_read_block()` / `proc_fd_write_block()` 先做 fd kind、用户缓冲区和长度校验，再 `copyin/copyout` 到内核临时缓冲，调用 pipe/console 阻塞接口。用户指针不能直接进 pipe 环形缓冲，避免内核解引用用户地址。
- fd 表、pipe 端点计数和 fork 继承沿用 P4.3/P4.4：fork 后父子各自持有读/写端引用，close 只减自己那一份；pipe 的 `readers/writers` 决定 EOF 和 EPIPE 边界。

### image 3 验收镜像

- P11.3 新增独立 flat 镜像 `user/exec-io/exec_io.asm`，固定链接在 `0x400000`，由 D lane 用 `eax=18 spawn(image_id=3, argv=0, envp=0)` 启动；父 ring3 只检查 image 3 的退出码。没有把三段阻塞用例塞进 ring3，因为 ring3 的 4KB code VMA 只剩 35B。
- 第一段：建 pipe、保持写端活着，空读 `read_block(fd,buf,4,2)` 必须返回 -2，验证 tick 超时。
- 第二段：建 pipe，数据页预写 `IORD`；`fork` 后子进程关闭读端、`sleep(20)` 再从 data 段写 4B；父关闭写端后 `read_block(...,500)` 必须返回 4 且内容为 `IORD`，再 `wait(child)` 得 status 0。读超时从 50 放宽到 500 tick，是因为 QEMU TCG 下子进程 sleep 后的调度窗口偶尔超过 50 tick；这不是条件丢失。
- 第三段：建 pipe、`fork`；父关闭写端但保留自己的读端，子关闭写端并 `sleep(100)` 后读 1B；父用 8 次 `write(fd,buf,8)` 填满 64B，再 `write_block(fd,buf,1,500)` 必须返回 1；子读到 1B 后 exit 0，父 wait 得 status 0。父若在 fork 后立即关自己的读端，pipe 会在父子 close 时序之间出现 `readers==0`，`write_block` 合法返回 -1；因此验收镜像刻意保留父读端。
- pipe payload 全部放 data 段（`0x401010`、`0x4010F0`），不能从 code 段 `io_word + 0x400000` 做 `copyin`：code VMA 只读，`address_space_copyin()` 会拒绝。image3 最终 644B（`user_io_exec_end=0x284`），成功写 `0x401040="IO13"`、console `"P11.3 IO OK\n"` 并 exit(0)，失败写 `"IOBAD\n"` 并按 1..12 退出。
- D lane 为 image 3 预留 `0x4012A0="IOB1"` 和 `0x4012A4` wait status；成功时 V 页 ADDRESS 底部显示 `io OK`，exit ring 记录 `REAP1 <pid> img3 a0 e0`。

### 构建与 QEMU 证据

- clean build：`kernel.bin=81,768B`、`boot.bin=512B`、`disk.img=1,474,560B`；`.text=73,769B`、`.rodata=7,744B`、`.data=232B`、`.bss=16,476B`；`__bss_start=0x93F80`、`__bss_end=0x97FDC`，距 `AEVUM_KERNEL_END=0x98000` 余量 36B。
- SHA256：kernel `940151ec21468b1a5eaf063c8c5e7f5b8bb9c98339b56adecba470cff60070dc`、boot `218ecc892630f5f723b8e3228898714b18d82bf31a4ad31071f9a3480b6ce3d2`、disk `5c435358e58f9008b0599935dd6529abc05a47b5b173665f72442c1e21cf8c55`。
- ring3 加入 P11.3 lane 后 `code_size` 一度到 4,169B；通过复用零初始化、首次 flag 改 `inc dword [flag]`、`.child_main_exit` 的 8 条 mov 改 xor+mov 等压缩，最终 `code_size=4,061B`（`user_program_end=0xFDD`），4KB 余量 35B。
- QEMU 最终证据：V 页 ADDRESS 选中 PID 7 显示 `io OK`、`REAP1 6 img3 a0 e0`、`CHILDREN live 0 zomb 0`；C 页 `IO b 3 w 2 tmo 1`、`SLEEP b 4 w 4 tmo 6`；P5.3 复测 `round 100/100 first 5 -> 5 live 1 state STRESS OK`、`PHYS 6/255`、`proc/AS/KSTK 1/12`；主页面仍为 `kt 4 s5 a1` 基线；串口无 fault/panic。

### 边界

- 等待队列是 16 槽全表广播，不是 per-object 链表：一次唤醒 O(16)，没有 FIFO 公平性，也没有按优先级选择；多个等待者同时被唤醒后由调度器重新选，可能重复抢同一条件。
- `ticks` 仍是 PIT tick 粒度（100Hz=10ms），不是高精度 deadline；超时与 P11.1 共用全局 `timeout_wake_total`，image3 的等待超时会进入 C 页 `SLEEP tmo` 口径，这是当前已知的统计混用。
- pipe 的 `writers/readers` 计数跟 fd 引用走，但 fork/close 时序仍可能让写者在边界处看到 `readers==0`；这是“端点已关”的真实语义，不是 lost wake。P11.7 已让 `read_block/write_block` 在条件不满足时响应 pending signal 并返回 -3；仍没有 `poll/select`、非阻塞标志位、部分写保证。
- console 只有输入队列可阻塞；输出没有队列满/背压路径。image 3 是独立 4KB code VMA，不参与 ring3 的 code_size 预算，但 spawn 仍固定 priority 1、不继承父优先级。

## 十四、P11.4 idle 停机与空闲调度

P11.3 的调度器把 `idle` 当成一个普通 READY 任务参与加权公平选择，所以即使 control/render 都在跑，idle 仍会拿到约 12% 的 tick，并在自己的循环里反复 `task_yield()`。P11.4 的目标不是再加一个空闲页，而是让 `idle` 回到“系统无事可做时才运行”的语义。

### 选择规则

- `include/kernel/task.h` 增加 `task_set_idle_task()`、`task_note_idle_hlt()`、`task_idle_hlt_total()`；`task.c` 增加静态 `struct task_struct *idle_task` 和 `u32 idle_hlt_total`。`arm_app_init()` 在 `task_create(0,"idle",...)` 之后调用 `task_set_idle_task(p_idle)`，避免在扫描时按名字比较字符串。
- `task_pick_next()` 改为同时收集非 idle 的 `best` 与 `idle_best`。只要存在任意非 idle READY，就返回 `best`，idle 完全不参与本轮 vruntime 比较；只有全系统没有非 idle READY 时才返回 `idle_best`。若两者都为空，沿用原有 `prev` 兜底路径。
- idle 仍是 `TASK_MAX` 内的静态任务，P11.9 起优先级 3（权重 1，但正常选择时被排除）、栈 `0xB000..0xBFFF`，不新增任务槽、不新增 BSS 大数组；`sizeof(struct task_struct)` 保持 112B，`tasks[]` 仍为 16×112B。

### 停机循环与 I 键探针

- `proc_idle()` 被选中后执行 `task_note_idle_hlt(); __asm__("sti; hlt")`。`sti` 保证 PIT 能再次进入并把 idle 抢占出去；`hlt` 让 CPU 在 halt 状态等待中断，而不是在 `task_yield()` 上空转。
- 正常机械臂运行时 control/render 始终 READY，idle 不会被选中，所以 C 页 idle 行在 PIT 3,113 tick 时仍是 `TICKS 0`、`CPU% 0`、`IDLE hlt 0`；这与 P11.3 的 12% 固定份额形成直接对比。
- 为了在单核演示里稳定制造“没有其它 READY”的窗口，主页面 I 键（扫描码 `0x17`）在无 demo、idle 未 block、phase=0 时设置 `idle_probe_until = task_tick_total() + 40`、`idle_probe_phase = 1`。control 与 render 的循环顶部检测 phase=1 后调用 `task_block()`，失败走 `aevum_fail`。
- idle 在 phase=1 且 tick 到期时 `task_wake(control)`、`task_wake(render)`，清 phase，再 `task_yield()`；下一轮 `task_pick_next()` 重新看到非 idle READY，立即返回 control/render，idle 不再 hlt。
- C 页第 21 行在 x=26 显示 `IDLE hlt`、x=35 显示计数，非零为绿色；计数只由 `task_note_idle_hlt()` 增加，不由渲染层估算。
- B 键 block/wake 路径保留：`idle_block_req` 仍让 idle 主动 `task_block()`，再次按键 `task_wake(idle_pid)`；P11.4 后 idle 平时不会被选中，B 键先 `task_force_idle_demo()` 放行一次；没有把这条调试路径和 I 键探针混在一起。

### 构建与 QEMU 证据

- 新增代码第一次 clean build 把 BSS 推到 `0x981FC`，越过旧 `AEVUM_KERNEL_END=0x98000` 0x1FC。按仓库既有约定扩 boot 读取窗口：`boot.asm` 从 192 扇区改为 208（第二段 64→80 扇区），窗口到 `0x9A000`；`config/memory.h` 的 `AEVUM_KERNEL_END` 同步改为 `0x9A000`，`kernel.ld` 注释同步。
- clean build：`kernel.bin=82,312B`、`boot.bin=512B`、`disk.img=1,474,560B`；`.text=74,225B`、`.rodata=7,824B`、`.data=232B`、`.bss=16,476B`；`__bss_start=0x941A0`、`__bss_end=0x981FC`，距 `0x9A000` 余量 3,588B，镜像距 106,496B 上限余量 24,184B。新增全局符号 `idle_hlt_total=0x945A0`、`idle_task=0x945A4`。
- SHA256：kernel `c1070904c321928d69f709b73746cd88a72a9bffb9cb233271e71662dda37a98`、boot `c41c5f5d350976a553acc1da6992175c53b2e00885f088e9a649675143800bb7`、disk `0cc40a815f3710cea1ba7991e3852bb7e63dc0e1246a93ebd6bce88a295e70c9`。
- ring3 未改，`code_size` 仍为 4,061B（`user_program_end=0xFDD`），4KB 余量 35B；image 3 仍为 644B。
- QEMU 基线：主页面 `kt 4 s5 a1 OK`；C 页 PIT 3,113 tick 时 idle `TICKS 0`、`CPU% 0`、`IDLE hlt 0`。
- I 键探针：C 页 `IDLE hlt 39`，idle `TICKS 39`、`CPU% 1%`，PIT 4,516 tick；探针目标 40 tick，实际 39 次 hlt，最后一次被到期 tick 截断。
- 探针结束后继续运行到 PIT 8,043 tick，`IDLE hlt` 仍为 39，idle `TICKS` 仍为 39；control/render 的 TICKS 继续增长，说明 idle 没有在它们 READY 时被选中。
- P5.3 复测 `round 100/100 first 5 -> 5 live 1 state STRESS OK`，`PHYS 6/255`、`proc/AS/KSTK 1/12`；主页面回到 `kt 4 s5 a1 OK`，串口无 fault/panic。

### 边界

- 这是“单核、固定 100Hz PIT、静态任务表”的 idle，不是通用 OS 的 idle loop：没有 SMP、APIC/HPET、tickless、idle governor、C-state、唤醒源统计和 per-CPU idle。
- I 键探针依赖 control/render 主动 block；它证明“非 idle READY 集合为空时选 idle 并 hlt”，不等于自然负载下系统会进入 idle。正常演示中 control/render 始终有工作，所以 idle 份额为 0% 是预期行为。
- `IDLE hlt` 计数只说明 idle 循环执行了多少次 `sti; hlt`；不统计每次 hlt 的停留时间、被哪个中断唤醒，也不区分 PIT 与键盘中断。
- boot 窗口扩到 208 扇区后，`kernel.bin` 上限从 98,304B 变为 106,496B；若继续加代码，仍需同时核算 BSS 与镜像两个上限，不能只改一个常量。

## 十五、P11.5 显式时间片与 PIT 延迟重调度

P11.4 之后调度器仍有一个结构缺口：IRQ0 每个 tick 都走到 `task_pick_next()`，所以“时间片”只存在于 `vruntime` 记账里，PIT 本身没有片概念。P11.5 把片变成每个任务显式的 `slice_left`，并让 IRQ0 只在片归零时才重选任务。

### 数据与调度规则

- `include/kernel/task.h` 增加 `TASK_SLICE_TICKS=4u`（PIT 100Hz 下 40ms）和 `task_slice_stats(quantum,expires,defers)`。
- `struct task_struct` 在 `waitq` 后增加 `u32 slice_left`。`sizeof(struct task_struct)` 从 112B 增至 116B，`tasks[]` 从 16×112B 增至 16×116B（`0x740`）；`boot_task` 也是 116B。
- `task_zero()` 把 `slice_left` 清 0；`task_boot()` 给 boot 任务、`task_create_common()` 给新任务都初始化为 `TASK_SLICE_TICKS`。`task_pick_next()` 在返回非 idle `best` 或 `idle_best` 前重置为整片；因此任何一次重选后的任务都有完整 4 tick。
- IRQ0 分支的顺序保持：`interrupt_eoi()`、`tick_total++`、`task_wake_expired(tick_total)`、当前任务 `cpu_ticks++`、`vruntime += WEIGHT_QUANTUM/weight`，然后递减 `slice_left`。若递减后仍大于 0，`tick_defer_total++` 并直接 `return (u32)frame`，不调用 `task_pick_next()`、不写切换轨迹、不改 `current_task`；若到 0，`slice_expire_total++` 才进入原有选择/切换路径。
- 提前返回发生在 `prev->ctx.esp = (u32)frame` 之后，当前任务的内核栈帧仍是最新可恢复上下文；`sched_reason` 保持上一次值，下一 tick 会被 `frame->vector == 0x20` 重新写成 `SCHED_TICK`。
- `task_yield()` 不保留剩余片：它进入 `task_pick_next()` 时，被选中的任务会拿到新的整片。也就是说，协作式任务主动让出即视为放弃本片剩余时间。
- `setpriority` 不改片长；P11.5 不做按权重缩放的动态片。

### C 页观测

- `app/arm/render/render.c` 在第 19 行 x=52 显示 `QUANTUM 4t`，x=64 显示 `EXP <count>`；第 24 行增加说明 `QUANTUM = PIT ticks per slice; EXP = slice expired`。`QUANTUM` 来自 `task_slice_stats()`，不是渲染层常量。
- `EXP` 与 `PREEMPTIONS` 分开：`EXP` 只表示片到期次数；片到期后如果 `task_pick_next()` 仍选回同一任务（例如 idle 是唯一 READY），`EXP` 增加但 `PREEMPTIONS` 不增加。

### 构建与 QEMU 证据

- clean build：`kernel.bin=82,664B`、`boot.bin=512B`、`disk.img=1,474,560B`；`.text=74,528B`、`.rodata=7,888B`、`.data=232B`、`.bss=16,540B`；`__bss_start=0x94300`、`__bss_end=0x9839C`，BSS 距 `0x9A000` 余 7,268B，镜像距 106,496B 上限余 23,832B；`sizeof(struct task_struct)=116B`。同时把 `Makefile` 的体积守卫从 98,304/192 扇区修正为 106,496/208 扇区，与 P11.4 的 boot 窗口一致。
- SHA256：kernel `d6d261d535583ec8669d6f85449eb7b850f392accf3df2139d7e8f39d34f3804`、boot `c41c5f5d350976a553acc1da6992175c53b2e00885f088e9a649675143800bb7`、disk `8d42c7a376647258cdf86298fd7a5e61bb74101c9d92b7e2b824d8dc4109f627`。
- ring3 未改，`code_size` 仍为 4,061B（`user_program_end=0xFDD`），4KB 余量 35B；image 3 仍为 644B。
- 普通协作负载：PIT 1,897 tick 时 C 页 `QUANTUM 4t`、`PREEMPTIONS 0`、`EXP 0`、`SWITCHES 5,725`，control/render 57%/43%、idle 0%。这不是片失效，而是 control/render 每轮都 `task_yield()`，每次让出都会重置整片。
- CPU-bound duel：按 `T` 创建 `spinA/spinB`，两者循环里都不 `task_yield()`；页面显示 `PIT PREEMPTIONS 20`，抢占磁带出现青/洋红交替块，A/B STEP 同步推进。
- 停止 duel 后 C 页：PIT 4,827 tick，`PREEMPTIONS 100`、`EXP 100`、`SWITCHES 16,040`；100 次片到期全部换了任务，说明 duel 路径确实每 4 tick 重选一次。
- I 键 idle 探针：`IDLE hlt 39`、idle `TICKS 39`、PIT 11,676；`PREEMPTIONS 100`、`EXP 109`。多出的 9 次是 idle 连续片到期但无非 idle READY、picker 仍选回 idle，正好验证 `EXP` 与 `PREEMPTIONS` 是两个口径。
- P5.3 复测 `round 100/100 first 5 -> 5 live 1 state STRESS OK`、`PHYS 6/255`、`proc/AS/KSTK 1/12`；主页面 `kt 4 s5 a1 OK`；串口无 fault/panic。

### 边界

- 片固定 4 tick，不按优先级缩放；100Hz 粒度下最短连续运行 40ms。高优先级只影响 `vruntime` 权重与长期份额，不延长单次片。
- 仍是单核、16 槽线性扫描；没有 O(1) runqueue、红黑树、deadline/EDF、SMP、per-CPU runqueue、负载均衡或实时调度类。
- 没有调度延迟、每任务等待时间、队列深度、片用完次数排行等统计；C 页只给全局 `EXP`。
- 等待队列广播非 FIFO、无 EINTR、无 poll/select，这些仍属于 P11.3 的等待语义缺口，P11.5 没有顺手扩大；P11.6 已补 FIFO，P11.7 已补 EINTR。

## 十六、P11.6 等待队列 ticket FIFO 与定向唤醒

P11.3 的 16 槽等待队列只有广播：一次 `wake_all` 把所有 `waitq==q` 的 BLOCKED 任务同时置 READY，谁先抢到条件由调度器重新决定。P11.6 在不引入 per-object 链表的前提下，把“已经阻塞的等待者”之间的唤醒顺序改成 ticket FIFO，并把常规数据到达从广播改成定向唤醒。

### 票据与入队规则

- `struct wait_queue` 从 `{ u8 wake_seq; }` 改为 `{ u32 next_ticket; u32 wakes; }`，`sizeof` 从 1B 增至 8B；9 个队列（pipe 4×2 + console 1）合计从 9B 增至 72B。
- `struct task_struct` 在 `waitq` 后增加 `u32 wait_ticket`，`sizeof` 从 116B 增至 120B；`tasks[]` 从 16×116B 增至 16×120B（`0x780`）。票据 0 表示“不在队列”，有效票据从 1 开始。
- `wait_queue_init()` 把 `next_ticket` 初始化为 1；`wait_ticket_alloc(wq)` 返回当前 `next_ticket++`，回绕由 `wait_queue_wake_one()` 的有符号差值比较处理。
- `task_block_on()` 首次进入对象阻塞时分配票据并更新 `wq_max_depth`；被 `wake_one` 唤醒后如果重查条件仍不满足，再次阻塞会保留原票据，不重新排到队尾。条件满足、超时、调度失败、任务退出/广播时才把 `waitq` 与 `wait_ticket` 一起清 0。
- `wait_queue_wake_one(wq)` 在线性扫描 16 槽时只考虑 `waitq==wq && state==TASK_BLOCKED` 的成员，选票据最小者置 READY，并只增加该队列的 `wakes`；不清被唤醒者的票据，保证它虚假唤醒后仍保留 FIFO 位置。
- `wait_queue_wake_all(wq)` 仍保留给关闭/EOF 等终止条件；它只在真正把 BLOCKED 成员改 READY 时计数，并清掉这些成员的票据。

### 对象接入

- `pipe_read()` 消费数据后先 `wake_one(write_wq)`；若缓冲里仍有数据，再 `wake_one(read_wq)`，让下一个读者继续接力。`pipe_write()` 写入成功后只 `wake_one(read_wq)`，不再把所有读者一起放行。
- `pipe_release()` 的端点关闭/EOF 路径继续 `wake_all`，因为“写端全关”必须同时叫醒所有读者，让它们各自看到 EOF。
- `console_input_push()` 只唤醒一个读者；`console_read()` 取走字符后若输入队列仍有积压，再唤醒下一个读者。
- 这是“已阻塞者 FIFO”，不是门票式强制排队：新到者如果条件已满足，可以直接读走数据，不会因为前面有阻塞者而排队。FIFO 只保证多个已经 BLOCKED 的等待者被 `wake_one` 选中时的顺序。

### C 页观测

- `app/arm/render/render.c` 第 23 行新增 `WQ blk <n> one <n> all <n> dep <n>`；第 24 行改为 `QUANTUM/EXP = slice; WQ one=directed, all=broadcast; CPU%=ticks/total`。
- `task_wq_stats(blocks,wake_one,wake_all,max_depth)` 中 `blocks` 复用 P11.3 的 `io_block_total`（首次进入对象阻塞的任务数），`one/all` 是定向/广播实际唤醒成员的累计次数，`dep` 是任一队列同时阻塞过的最大深度。

### image 3 三等待者验收

- 不新增 image 4，也不改 ring3，避免动 P11.2 只剩 5B 的 4KB code VMA；直接在 P11.3 image 3 `user/exec-io/exec_io.asm` 上扩展。
- 原有空 pipe 超时、fork 后读 `IORD`、64B 填满后阻塞写三段 P11.3 测试保持不变。
- P11.6 新增 data pipe `0x401100`、result pipe `0x401108`、三个子 PID `0x401110/114/118`、延迟 `0x40111C`、id `0x401120`、ready/order/counter/token/child buf/status `0x401124..0x401138`。
- 父进程 fork 三个子进程，延迟 20/40/60 tick，id 分别为 `1/2/3`；父关闭 data 读端和 result 写端，只保留 data 写端与 result 读端。
- 子进程关闭继承的 data 写端和 result 读端，sleep 后向 result pipe 写 `R`，再对同一 data pipe 读端执行 `read_block(...,500)`，读到 token 后回写自己的 id。
- 父先收三个 `R`，sleep 30 tick，再每隔 50 tick 写 A/B/C；读回三个 id 必须严格为 `1/2/3`，然后 wait 三个子进程，状态必须为 0。
- 失败码新增 13..19；成功先输出 `P11.3 IO OK\n`，再输出 `P11.6 WQ OK\n`，最后写 `0x401040="IO13"` 并 `exit(0)`。D lane 仍只检查 image 3 退出码并写 `0x4012A0="IOB1"`，不需要改 ring3。

### 构建与 QEMU 证据

- clean build：`make clean && make` RC=0，无编译 warning；`kernel.bin=84,264B`（P11.5 82,664B，+1,600B）；`size kernel.elf` 的 text 列 84,022B、`.data=232B`、`.bss=16,700B`；`__bss_start=0x94940`、`__bss_end=0x98A7C`，BSS 距 `AEVUM_KERNEL_END=0x9A000` 余 `0x1584`（5,508B）；镜像距 106,496B 上限余 22,232B；`sizeof(struct task_struct)=120B`、`sizeof(struct wait_queue)=8B`。SHA256 kernel `c9a053b9f04d30f4e4e34fa1305fdfe7ed62a60a507849708847b34d429219e1`、boot `c41c5f5d350976a553acc1da6992175c53b2e00885f088e9a649675143800bb7`、disk `e2a8c563fada0577ae08e43c767681a2405a386e179d643a92eb2512a1a78d2c`。
- 主页面：`kt 4 s5 a1 OK`，机械臂正常，control/render 57/43，idle 0%。
- P5.3 复测：按 `S` 进入压测页，`round 100/100 first 5 -> 5 live 1 state STRESS OK`、`PHYS 6/255`、`proc/AS/KSTK 1/12`，说明新增等待队列字段没有破坏 100 轮 fork/wait 回收。
- V/ADDRESS 选中 PID 7 的 userD：`REAP1 6 img 3 a0 e0`、`CHILDREN live 0 zomb 0`、`blk 8 / 1`，底部 `io OK`；image 3 以 0 退出，失败码 13..19 未触发。
- C 页：PIT 11,473 tick，`PREEMPTIONS 0`、`EXP 0`，`SLEEP b 11 w 11 tmo 13`、`IO b 9 w 8 tmo 1`、`WQ blk 9 one 8 all 0 dep 3`、`IDLE hlt 0`。`dep 3` 证明同一 data 队列上同时存在过 3 个 BLOCKED 等待者；`one 8` 证明定向唤醒实际发生；`all 0` 是本轮没有“关闭/EOF 时仍有等待者”的广播路径被走到，属于预期。
- 额外按 `P` 触发 PID probe 后再看 C 页：PIT 14,948 tick、`PREEMPTIONS 23`、`EXP 23`，证明 P11.6 改动后 PIT 片到期和调度切换仍在工作。
- `P11.6 WQ OK` 的 console 文本没有直接抓到：UART serial 同时承载高频二进制关节状态帧，无法可靠 grep；通过 image 3 退出码 0、V 页 `img 3 a0 e0 / io OK` 与 `dep 3 / one 8` 间接证明 FIFO 三段等待通过。

### 边界

- 只保证“已经 BLOCKED 的等待者”按票据唤醒；新到者可以插队，不是门票式严格 FIFO。
- 没有 per-object 链表，唤醒仍是 16 槽线性扫描；没有优先级等待队列、等待时间/唤醒延迟统计、poll/select、SMP。EINTR 已由 P11.7 补上。
- 票据只在条件满足/超时/退出/广播时清除；虚假唤醒后重入队保留原票据是刻意行为，避免被反复唤醒的等待者永远排到队尾。
- `wake_all` 仍用于关闭/EOF；常规数据到达只 `wake_one`，因此多个读者不会同时被叫醒后重复抢同一份数据。

## 十七、P11.7 可中断阻塞（EINTR）

P11.6 补上了等待队列的 FIFO 与定向唤醒，但所有阻塞点仍只会返回“条件满足 / 超时 / 错误”。P11.7 把已有的进程 pending signal 接入阻塞判断：条件不满足且当前进程有 pending 信号时，不再继续睡，而是返回 -3（EINTR），让用户态能先处理信号或子进程退出，再决定是否重试。

> P11.8 已改变这里的消费点：阻塞 helper 现在只 `peek`，不再在阻塞点清 pending；真正的消费与 handler 投递在返回用户态前由 `process_signal_deliver_async()` 完成。下面描述的是 P11.7 当时的行为，保留作历史记录。

### 内部返回码与信号消费

- `process_signal_take_current()` 在 `kernel/proc/process.c` 中按信号号从 1 到 31 扫描 `process->pending`，取走最低位并清掉该 bit；没有 pending 返回 0。它不是新的异步投递器，只是把“有信号待处理”变成一个可消费的中断令牌。
- 当前内核没有异步用户 handler 投递路径，SIGCHLD 只在子进程退出时由 `proc_notify_parent()` 置 pending；因此如果不清 bit，用户态每次重试阻塞都会立刻再次 EINTR。P11.7 的语义是“每次 EINTR 消费一个 pending 位”；`sig_count/sigchld_count` 仍保留历史累计，不清零。
- `task_block_until()`、`task_block_until_timeout()`、`task_block_on()` 在 `cli` 窗口内先查条件；条件满足仍然优先返回 0。随后定时版本查绝对 deadline，到期返回 1；deadline 未到才检查 pending，命中则清 `wake_tick/waitq/wait_ticket`，递增 `eintr_total`，返回内部码 2。
- 同一 tick 内条件、超时、信号同时成立时的优先级是“条件 > 超时 > 信号”。因此 `wait_timeout` 在 deadline 已到的 tick 仍返回 0 超时，不会因为同一 tick 的子进程 SIGCHLD 改报 -3。
- `ticks=0` 的 `sleep`、`read_block`、`write_block`、`wait_timeout` 仍只做一次非阻塞查询，不进入 BLOCKED，也不检查 pending；它们保持 P11.1/P11.3 的旧语义。

### 用户 ABI 映射

- `task_sleep_ticks()`：内部码 2 映射为 -3，成功仍 0，其它错误 -1。
- `pipe_read_block()`、`pipe_write_block()`、`console_read_block()`：内部码 2 映射为 -3；成功字节数、EOF 0、参数/端点错误 -1、超时 -2 不变。
- `process_wait_common()`：timed 和 untimed 分支都在 `task_block_*` 返回 2 时直接返回 -3；`wait` 成功仍返回子 PID，`wait_timeout` 超时仍返回 0。
- `process_thread_join_current()`：阻塞返回 2 时返回 -3；syscall case 22 单独保留 -3，不再把所有非 0 结果压成 -1。`thread_detach` 等其它非阻塞错误仍是 -1。
- P13.9 补正：join 不能只靠“取到 pending”判 EINTR。SIGCHLD 的默认动作是 ignore，pending 可能在返回用户态时已被消费，而 worker 已 ZOMBIE；此时旧循环在 `TASK_ZOMBIE` 分支直接返回 0。现在每轮重查先执行 `proc_has_zombie_child(self,0)`，仍有未回收子进程就直接返回 -3，再检查 pending。第二次 join 在 `wait` 回收后正常返回 0。
- `read_block/write_block/sleep/wait/wait_timeout/thread_join` 的旧参数、旧成功返回值和旧错误码全部保持不变；只有“阻塞中被 pending signal 打断”这一种情况新增 -3。
- `kthread_join()` 继续使用 `task_block_until()`；内核线程没有 PCB，`process_signal_take_current()` 返回 0，所以 P11.7 不改变 kthread 的 join 语义。

### C 页观测

- `task.c` 新增静态 `eintr_total` 与 `task_eintr_total()`；每次内部码 2 返回时只加 1。
- `render.c` 第 22 行改为 `priority 0..3 -> weight 8..1; EINTR <n>`，数字放在第 39 列；非 0 用绿色。
- P11.7 没有新增 task 字段，`sizeof(struct task_struct)` 仍为 120B，`sizeof(struct wait_queue)` 仍为 8B；新增的只是 4B 统计全局。

### image 3 五段 EINTR 验收

- 仍不新增 image 4、不改 ring3；在 P11.3/P11.6 的 image 3 上继续扩展，新数据区从 `0x401140` 开始：两个 pipe `0x401140/0x401148`，子 PID `0x401150/0x401154`，status `0x401158`，TID `0x40115C`，线程栈顶 `0x401F00`（同一 data 页）。
- 场景 1：fork 子进程 sleep 20 后 exit(0)，父进程 `sleep(200)`；子退出置 SIGCHLD 并唤醒父进程，父的 sleep 必须返回 -3；随后 `wait` 拿到该子 PID 和状态 0。
- 场景 2：创建 pipe，父进程保留写端，子进程只保留写端并 sleep 20 后 exit(0)；子退出后 pipe 仍有父进程写端，非 EOF，父 `read_block(1B,500)` 必须返回 -3；关闭两端后 `wait` 子进程状态 0。
- 场景 3：创建 pipe，父进程保留读端并填满 64B，子进程只保留读端并 sleep 20 后 exit(0)；子退出后读者仍在，写条件不满足，父 `write_block(1B,500)` 必须返回 -3；关闭两端后 `wait` 状态 0。
- 场景 4：fork 长子 A（sleep 200 后 exit 0）和次子 B（sleep 20 后 exit 7）；父 `wait_timeout(A,200)` 在 B 退出时收到 SIGCHLD，必须返回 -3；随后 `wait(B)` 拿到状态 7，再 `wait(A)` 拿到状态 0。
- 场景 5：fork 子 C（sleep 20 后 exit 0），clone 一个 worker 线程；父 `thread_join(worker)` 在 C 退出时返回 -3；`wait(C)` 后再次 join worker 成功返回 0，状态 0。worker 不能用 sleep，否则 SIGCHLD 会同时打断 worker 的 sleep 并抢走同一进程的 pending 位；这里用纯用户态计数循环保持 RUNNING/READY，拖到子进程退出之后才 `thread_exit(0)`。
- 失败码新增 20..25；成功先输出 `P11.3 IO OK\n`、`P11.6 WQ OK\n`、`P11.7 EINTR OK\n`，最后写 `0x401040="IO13"` 并 `exit(0)`。D lane 仍只检查 image 3 退出码并写 `0x4012A0="IOB1"`。

### 构建与 QEMU 证据

- clean build：`make clean && make` RC=0，无编译 warning。`kernel.bin=85,640B`（P11.6 84,264B，+1,376B）；`size kernel.elf` 的 text 列 85,369B、`.data=232B`、`.bss=16,700B`；`__bss_start=0x94EA0`、`__bss_end=0x98FDC`，距 `AEVUM_KERNEL_END=0x9A000` 余 `0x1024`（4,132B）；镜像距 106,496B 上限余 20,856B。`sizeof(struct task_struct)=120B`、`sizeof(struct wait_queue)=8B`。image 3 `user_io_exec_start=0x81380..0x81D0F`，代码 2,447B，仍小于 4KB code VMA。
- SHA256：kernel `d21a23dd6d28f580793ad0b23bff112381f60749d4e0a4d4ebf90910a95db1ee`、boot `c41c5f5d350976a553acc1da6992175c53b2e00885f088e9a649675143800bb7`、disk `03f1fd15d5f0dff0a14a84caf4708b95930a13bad61373bbb06327a1bce382f1`。
- 主页面：`kt 4 s5 a1 OK`，机械臂正常，control/render 57/43，idle 0%。
- V/ADDRESS 选中 PID 7 的 userD：`REAP1 6 img 3 a0 e0`、`CHILDREN live 0 zomb 0`、`SIG pending 00000000 last 17 count 11 child 11`，说明五段 EINTR 路径跑完且没有遗留 pending；image 3 以 0 退出，失败码 20..25 未触发。
- C 页：PIT 7,222 tick，`PREEMPTIONS 0`、`EXP 0`，`SLEEP b 18 w 14 tmo 16`、`IO b 11 w 8 tmo 1`、`WQ blk 11 one 8 all 0 dep 3`、`EINTR 7`、`IDLE hlt 0`。`EINTR 7` 中五个是 P11.7 的显式路径，另外两次来自更早 P11.3/P11.6 阻塞用例的子进程退出竞态；image 3 的五处 `cmp eax,-3` 都通过。
- P5.3 复测：按 `S` 进入压测页，`round 100/100 first 5 -> 5 live 1 state STRESS OK`、`PHYS 6/255`、`proc/AS/KSTK 1/12`，说明 EINTR 接入没有破坏 fork/wait 回收。
- `P11.7 EINTR OK` 的 console 文本在 P13.9 修复后已可直接从 UART serial 抓到（`p139-image3-chain.log`）；此前用 image 3 退出码 0、V 页 `img 3 a0 e0`、`SIG pending 0` 和 C 页 `EINTR 7` 间接证明，现改为直接证据优先。

### 边界

- 只做“已有 pending signal 打断阻塞”，不新增 `kill()`、信号排队、异步用户 handler 投递、`SA_RESTART` 或信号 mask 语义；P11.7 不是完整 POSIX 信号实现。
- pending 是进程级的，没有 per-thread pending；多线程进程里任何一个任务在可中断阻塞点都可能消费掉同一个 pending 位。image 3 的 thread_join 用例刻意让 worker 保持 RUNNING/READY，避免 worker 抢走 SIGCHLD。
- EINTR 只验证 SIGCHLD；SIGINT/SIGTERM/同步 fault 的 EINTR 路径没有用户态注入手段，也没有重启系统调用的选项。
- 同一 tick 的优先级是条件 > 超时 > 信号；如果用户要求“信号先于超时”，需要另改顺序，当前没有这样做。
- 仍没有 poll/select、非阻塞标志位、部分写保证、等待延迟统计、per-object 链表、SMP；也不跨到 P12 文件系统/网络。

## 十八、P11.8 kill 与异步信号投递

P11.7 只把 pending signal 变成阻塞 syscall 的 EINTR，没有用户态注入手段，也没有真正的异步 handler。P11.8 补上 `kill()`、返回用户态前的异步投递，以及只针对用户 handler 的最小 `SA_RESTART`。

### 用户 ABI

- 新增 `eax=30 kill(ebx=pid, ecx=sig)`，成功 0，参数/权限/目标错误 -1。没有 uid/gid，只允许当前进程向自己或直接子进程发信号；`sig=0` 只做存在性检查；`SIGSTOP`（19）没有作业控制，直接拒绝；目标必须是 `PROC_LIVE`。
- 新增 `eax=31 sigaction_flags(ebx=sig, ecx=handler, edx=mask, esi=flags)`；旧 `eax=11 sigaction` 仍等价 flags=0。`SIGKILL(9)`/`SIGSTOP(19)` 不能被覆盖，flags 只保留 `SA_RESTART=0x10000000`。
- 已定义 `SIGINT=2`、`SIGKILL=9`、`SIGTERM=15`、`SIGSTOP=19`；signal frame、sigreturn、handler 表与 fork 继承规则沿用 P3.2。`fork` 不继承 pending。

### pending 与异步投递

- `process_signal_peek_current()` 只返回最低位可投递 pending，不清 bit；`process_signal_take_current()` 取走并清 bit，同时写 `last_sig`。两者都跳过当前 `sig_mask` 屏蔽位。
- P11.7 的 `task_block_signal()` 改为 peek，只负责把阻塞 syscall 变成 -3；真正的消费移到 `process_signal_deliver_async()`。这样 EINTR 和 handler 投递不会各消费一次，也不会在阻塞点丢掉信号。
- `process_signal_deliver_async(frame)` 只在 `frame->cs` 的 CPL=3 时工作：IGN 直接消费；`SIGCHLD` 的 DFL 视为忽略；其它 DFL 调 `process_terminate_current(sig)` 后 `task_exit()`；用户 handler 调用 `process_signal_deliver(frame,sig,0xFFFFFFFFu)` 构造 signal frame。第三个参数是“同步异常 vector”哨兵，不能传 0；`EXC_DE` 的值就是 0，传 0 会让 `proc_fault_skip_len()` 把它误判成同步 #DE 而直接失败，handler 永远不投递。一次只投递一个，下一次返回用户态再继续。
- `loader.asm` 在 `int80_stub` 的 `syscall_dispatch` 返回后、以及 `task_common` 的 `task_schedule_irq` 返回后各调用一次 `process_signal_deliver_async`；覆盖 syscall 返回、PIT 抢占返回和 `task_yield` 三条回用户态路径。同步异常路径本轮不叠加异步投递。

### 最小 SA_RESTART

- `syscall_dispatch()` 进入时保存原 `nr`；阻塞 syscall 返回 -3 时调用 `process_signal_restart_prepare(frame,nr)`。
- 只有同时满足：最低位可投递信号有用户 handler、handler flags 带 `SA_RESTART`、`frame->eip-2` 处确实是 `CD 80`，才把 `frame->eip -= 2`、`frame->eax = nr`。
- 异步投递把这个“回到 int 0x80 入口”的帧存进 signal frame；handler 的 sigreturn 恢复后重新执行原 syscall。参数仍在 ebx/ecx/edx/esi，不额外保存。默认终止、IGN、无 handler 或非 `int 0x80` 返回点都不重启。

### image 3 新增四段验收

- 数据区新增子 PID `0x401164`、handler 标志 `0x401050`、image4 PID `0x401170` / 状态 `0x401174`；父失败码 26..29，子进程 sigaction/sleep/handler 失败码 40/41/42。成功在原有 `P11.3 IO OK`、`P11.6 WQ OK`、`P11.7 EINTR OK` 之后输出 `P11.8 KILL OK`，最后写 `IO13` 并 exit(0)。
- 场景 6：子进程装 SIGINT handler（flags=0），`sleep(200)`；父 sleep20，先 `kill(pid,0)` 做存在性检查，再 `kill(pid,SIGINT)`。子 sleep 必须返回 -3、handler 标志置 1、exit(0)；父 wait 状态 0。
- 场景 7：同场景但 handler flags=`SA_RESTART`；子 sleep 必须返回 0、handler 标志 1、exit(0)。证明 handler 执行后 sigreturn 重执行了 sleep，而不是直接返回 -3。
- 场景 8：子进程不装 handler，`sleep(200)`；父 `kill(pid,SIGTERM)`。子必须在返回用户态前按 DFL 终止，父 wait 状态为 `0x8000000F`。
- 场景 9：子进程装 SIGINT handler 后跑纯用户态计数循环，不发 syscall；外层 100,000 次、内层 1,000 次，每轮检查 `0x401050`，handler 置 1 即 `exit(90)`，超时才 `.child_bad29`。固定 200×2,000,000 会跑过父进程的 20 tick kill，原先的失败码 29 是测序竞态，不是投递失败。

### 构建与 QEMU 证据

- clean build：`make clean && make` RC=0，无 warning/error。`kernel.bin=87,080B`（P11.7 85,640B，+1,440B）；`size kernel.elf`：text 86,819B、data 232B、bss 16,700B；`__bss_start=0x95440`、`__bss_end=0x9957C`，距 `AEVUM_KERNEL_END=0x9A000` 余 `0xA84`（2,692B）；镜像距 106,496B 上限余 19,416B。image 3 代码 `0x400000..` 共 3,208B，仍小于 4KB code VMA。本轮未新增 task 字段，`sizeof(task_struct)=120B`、`sizeof(wait_queue)=8B` 沿用 P11.7 口径。
- SHA256：kernel `d5a505837bb2938b26f00332b728bd6c98b4b9e520956742414c8669593881fe`、boot `c41c5f5d350976a553acc1da6992175c53b2e00885f088e9a649675143800bb7`、disk `35928ba63ec756e7eba671227d98a8aabf7a6a355c792259eb644ac8a4bc9dc6`。
- 主页面 `kt 4 s5 a1 OK`，control/render 57/43，idle 0%。P5.3 按 `S` 进入后 `round 100/100 first 6 ->6 live 1 state STRESS OK`、`PHYS 6/255`、`proc/AS/KSTK 1/12`。
- V/ADDRESS 选中 userD：`REAP1 6 img 3 a0 e0`、`CHILDREN live 0 zomb 0`、`SIG pending 00000000 last 17 count 11 child 11`，说明 image 3 以 0 退出、新增四段没有留下 pending。
- C 页：`EINTR 7`、`SLEEP b 18 w 14 tmo 16`、`IO b 11 w 8 tmo 1`、`WQ blk 11 one 8 all 0 dep 3`、`PREEMPTIONS 0 / EXP 0`、`IDLE hlt 0`。P13.9 修复后 UART 已直接捕获 `P11.8 KILL OK`（`p139-image3-chain.log`）；此前“串口同时承载高频二进制关节状态帧、无法抓文本”的判断不再成立。
- 调试口径更正：V `SLOT` 页底部的 `exit 10 st 0` 是全局 exit ring 的历史记录，不是 userD 的退出码；P11.7 对照镜像同样显示该历史记录。P11.8 验收必须看 `ADDRESS` 页的 `REAP1 ... img 3 a0 e0`。

### 边界

- `kill` 只有 self/直接子进程权限，没有 uid/gid、进程组、会话、作业控制、`SIGSTOP/SIGCONT`、信号排队或实时信号；同一信号多次 pending 会合并成一位。
- pending 仍是进程级，没有 per-thread pending；多线程进程里任何线程都可能先看到同一个 pending。没有 `SA_SIGINFO`、`SA_NODEFER`、`sigprocmask` 用户 ABI；handler 期间 `sig_mask` 只保存/恢复 `sigaction.mask`。
- `SA_RESTART` 只覆盖“阻塞 syscall 返回 -3、且返回点是 `int 0x80`”的用户 handler 场景；不重启被同步异常打断的指令，不覆盖 read/write 部分传输，也不改变 -1/-2 错误码。
- 异步投递只在返回用户态前发生；纯内核线程没有 PCB，不参与。仍没有 poll/select、SMP、P12 文件系统/网络。

## 十九、P11.9 CFS-lite 权重与唤醒下界

P11.2 的 `task_weight()` 实际返回 `priority + 1`，priority 0 只拿到权重 1，和“0 最高”的 ABI 文档相反；A0 实测 4 任务 `10.40/20.00/30.40/39.20`，2 任务 `20.00/80.00`。P11.9 只修权重方向和睡眠唤醒信用，不上完整 EEVDF。

### 调度规则

- `priority 0..3` 对应权重 `8/4/2/1`，即 `task_weight = 1 << (TASK_PRIORITY_MAX - priority)`。`WEIGHT_QUANTUM=64` 可被四个权重整除，逐 tick 的 `vruntime += 64 / weight` 没有余数损失。
- 选择 READY 中 `vruntime` 最小者；固定 `TASK_SLICE_TICKS=4`，同值按 `prev` 之后的槽位轮转。所有权重为正，最低任务仍会轮到，不做 FIFO 式永久抢占。
- 新增 64 位静态 `min_vruntime`，只增不减；刷新时只统计非 idle 的 READY/RUNNING 任务，idle 的 0 不会把下界永久钉在 0。睡眠任务被 `task_wake_expired()`、`task_wake()`、`task_wake_process()`、kthread waiter 和 wait queue 唤醒时，先把 `vruntime` 钳到 `min_vruntime`。
- 新任务、fork 子进程和 clone 线程都从 `min_vruntime` 起跑，不再用 0 值抢历史信用；fork 子仍比父任务先获得一次运行机会，因为父随后进入 wait，子在下界、父已高于下界。
- control/render/idle 的创建优先级改为 0/1/3；`kping`/`korph` 改为 3，避免新的 0 最高语义把后台 kthread 抬到控制任务上面。

### A1 实测

- 4 任务（P0..P3）：`52.80% / 26.40% / 13.60% / 7.20%`，总 500 tick，3 次一致；Linux CFS 对照 `53.34 / 26.64 / 13.25 / 6.74`。
- 2 任务（P0/P3）：`88.80% / 11.20%`，3 次一致；Linux CFS 对照 `88.67 / 11.33`。
- 低优先级 P3 在 500 tick 里仍拿到 36 tick；没有出现 FIFO 4 任务的 `99.97/0.01/0.01/0.00` 饥饿。
- 正常 clean build：`kernel.bin=87,720B`（A0 87,496B，+224B）；bench build `38,308B`。正常内核 QEMU 启动无 fault/panic；bench 构建 4/2 任务各 3 次通过。

### 边界

- 仍是固定 4 tick 片，没有目标延迟、最小粒度、动态片长或唤醒抢占；4 任务误差主要来自片量化，量级小于 1 个百分点。
- `min_vruntime` 只做唤醒钳制，不做完整 lag 跟踪、组调度、EEVDF eligibility 或 deadline；不改变 `task_struct` 布局，不新增用户 ABI。
- 本轮不验证 K3 唤醒延迟、K4 周期抖动、K5 睡眠补偿的份额收敛；`setpriority` 仍只改后续记账，不重算历史 `vruntime`。

## P12.1 只读 ramdisk 与最小文件 ABI

P12.1 只做内核内嵌只读 ramdisk 和单层文件名读取，不接 ATA，不做写文件、目录、权限、cwd 或路径解析。旧 `read/close/write` 与 15/16/28/29 的 fd 语义保持不变，新增 `eax=32 open(path,flags)`。

### ramdisk 镜像

- `kernel/fs/ramfs/ramdisk.asm`：镜像头 16B，magic `AEVR`（`0x52564541`）、version 1、count 2、reserved；每个 entry 24B，16B NUL 结尾文件名 + 4B offset + 4B size。
- 文件只有两个：`hello.txt` 26B（`Hello from Aevum ramdisk!\n`）、`motd.txt` 30B（`AEVUM P12.1 READ-ONLY RAMDISK\n`）。镜像总大小 120B，位于内核 rodata `0x93B54..0x93BCC`。
- `kernel/fs/ramfs/ramfs.c`：`ramfs_init()` 校验 magic/version/count、文件名 NUL、offset/size 边界，把目录解析到静态 `ramfs_files[4]`；`ramfs_lookup()` 只做 16B 内精确匹配；`ramfs_read()` 按 offset/len 复制，EOF 返回 0，非法参数返回 -1。
- `kernel/main/main.c` 在 `process_boot()` 之后、`arm_app_init()` 之前调用 `ramfs_init()`；镜像非法直接 `aevum_fail("ramfs","image","dependency",...)`，不进入用户态。

### fd 与系统调用

- `include/kernel/proc/fd.h` 新增 `PROC_FD_RAMFS_FILE=5`；`struct proc_fd_entry` 改为 8B union + 位域：`union { struct pipe *pipe; const struct ramfs_file *file; }`、`kind:3`、`offset:24`、`reserved:5`。之前按 `pipe/file/offset/kind` 直接扩展会把 `__bss_end` 推过 `AEVUM_KERNEL_END`，打包后才回到预算内。
- `proc_fd_open_ramfs()`：flags 只接受 0；用户路径逐字节 copyin，最多 16B 且必须以 NUL 结束；空路径、超长、非 NUL、非法 flags、查不到文件全部返回 -1。成功从 fd 2 起分配，返回 fd 号。
- `proc_fd_read`/`read_block` 增加 ramfs 分支：copyout 成功后才推进 `offset`；EOF 返回 0；非法 fd/缓冲区返回 -1。`write`/`write_block` 对 ramfs 返回 -1。`close` 走通用关闭，之后 `read` 返回 -1。
- `arch/x86/cpu/syscall/syscall.c` 新增 `case 32: open(path,flags)`。`process.c` 增加 image4 的 `extern` 与 `image_id==4` 分支。
- fork 复制 fd 表时保留 ramfs file 指针和当前 offset；父子 offset 各自独立，不是完整 POSIX 共享文件偏移语义。exec 保留 fd 表，exit/信号终止/reap 关闭全部 fd。
- `app/user/render/draw.c` 增加 `RAMF`；`app/user/render/fd.c` 图例改为 `CONR/CONW console, PIPR/PIPW pipe, RAMF ramfs; CLOSED ----`。

### image 3 / image 4 验收

- `user/exec-ramfs/exec_ramfs.asm`：固定 `0x400000`，426B；验证 `open("hello.txt",0)` 得 fd 2、`read` 32B 返回 26、校验 `"Hell"` 与 offset25 换行、再次 `read` 返回 0 EOF、`write` 返回 -1、`close` 返回 0、关闭后 `read` 返回 -1、打开不存在文件返回 -1、`open(...,flags=1)` 返回 -1、打开 `motd.txt` 得 fd 2、`read` 30B、校验 `"AEVU"` 与 offset29 换行，最后输出 `P12.1 RAMFS OK` 并 exit 0。失败码 40..46。
- ring3 代码页只剩约 5B，因此不在 ring3 里加 image4 分支；image3 在 P11.8 成功路径末尾先关闭 fd 2..7（`eax=17` close 循环），再 `spawn(image_id=4)` 并 `wait`，image4 非 0 时 image3 写失败码 30 退出。清 fd 是因为 image3 自己用 fd 2/3 做过 pipe，若不关，image4 的 `open("hello.txt")` 会拿到 fd 3 而不是 2，断言失败 40。image3 当前 `0x813C0..0x820FF` 共 3,391B，仍小于 4KB code VMA。
- 同时修正用户镜像的绝对地址表达式：`intr_thread + 0x400000` 在最终内核链接后会把内核符号 `0x82045` 再加一次用户基址，得到 `0x482045`，被 clone 的入口范围检查拒绝；image4 的 `hello_path/missing_path/motd_path/ramfs_ok + 0x400000` 同样会落到 `0x48xxxx`，导致用户态 `#GP`。统一改成 `label - image_start + 0x400000`，入口回到 `0x400C6A`，路径回到 `0x40017C/0x40018F/0x400186`。

### 构建与 QEMU 证据

- clean build：`make clean && make` RC=0，无 warning/error。`kernel.bin=89,064B`（P11.8 87,080B，+1,984B）；`size kernel.elf`：text 88,811B、data 232B、bss 16,796B；`__bss_start=0x95C00`、`__bss_end=0x99D9C`，距 `AEVUM_KERNEL_END=0x9A000` 余 `0x264`（612B）；镜像距 106,496B 上限余 17,432B。image3 `0x813A0..0x82075` 共 3,285B；image4 `0x82080..0x8222A` 共 426B；ramdisk 120B。
- SHA256：kernel `9bfec731755cdb27dbe5781f231d8a92f6ccf1f24045cf4507c79794c2667d6b`、boot `c41c5f5d350976a553acc1da6992175c53b2e00885f088e9a649675143800bb7`、disk `068e091ab58368ac728504e7fb286ed5077d667786ffd62b2f9c9faeb835b9b1`。
- 主页面 `kt 4 s5 a1 OK`；P5.3 仍 `round 100/100 ... STRESS OK`、`PHYS 6/255`。V/ADDRESS 选中 userD：`REAP1 6 img 3 a0 e0`、`CHILDREN live 0 zomb 0 dead 0`、`SIG pending 00000000 last 17 count 11 child 11`；`THREAD tid 6 join 0 ... ok THRD`。
- image3 只有在 image4 返回 0 时才以 0 退出；image4 内部失败 40..46 会被 image3 映射成 30。因此 `REAP1 6 img 3 a0 e0` 同时证明 image4 的 open/read/EOF/write 拒绝/close/非法 flags/不存在文件/motd 全链路通过。
- `P12.1 RAMFS OK` 的 console 文本在 P13.9 修复后已能从 UART serial 直接抓到（`p139-image3-chain.log`）；此前用 image3 exit 0、父 wait 状态 0、V 页 `img 3 a0 e0` 和 FD 页 `RAMF` 图例间接证明，现改为直接证据优先。

### 边界

- 只有单层文件名；没有目录、`/`、`.`、`..`、cwd、路径规范化或长路径。名字最多 15 字符 + NUL。
- 只读；没有 ATA、块设备、写文件、创建、删除、rename、追加、truncate、权限、uid/gid 或文件元数据。`flags` 只接受 0，不接受 `O_CREAT/O_TRUNC/O_APPEND`。
- 没有 page cache、lseek、fstat、mmap、poll/select；`read` 只按 fd 当前 offset 顺序复制。`offset` 宽度 24 位，单文件上限受镜像和该字段约束。
- fork 只复制 file 指针与当前 offset，父子之后各自推进，不共享 offset；这不是完整 POSIX 文件描述符语义。exec 保留 fd 表，exit/信号终止/reap 关闭。
- 不跨 P12.2：不接 VFS、目录树、块设备、写路径、权限或 cwd；不引入 SMP、per-thread fd 表或网络文件系统。

## P13.1 RT O(1) 就绪队列

P13.1 只改 RT 类任务的就绪队列，fair 类继续走 CFS-lite 的 `vruntime` 扫描；不改用户 ABI，不改 idle 规则，也不把 O(1) 扩成 VFS/文件系统线。

### 队列结构

- `struct task_struct` 新增 `u8 rt_prev/rt_next/rt_prio/rt_queued`；`0xFF` 表示空槽。槽号直接复用 `tasks[]` 下标，不引入指针。
- `TASK_RT_PRIO_COUNT = TASK_PRIORITY_MAX + 1 = 4`，`TASK_RT_NONE = 0xFF`；静态 `rt_head[4]`、`rt_tail[4]`、`rt_mask` 各一份。
- `rt_enqueue()` 按优先级尾插，`rt_dequeue()` 摘链并清 `rt_queued/rt_prio`，`rt_pop_head()` 取队头，`rt_lowest_priority()` 用位图找最高优先级。
- `task_pick_next()` 先查 `rt_mask`：有 RT READY 就取最高优先级队头；RT 队列为空才进入 fair 扫描。fair 扫描显式 `if (t->rt) continue;`，RT 不再参与 `vruntime` 比较。
- RT 同优先级 FIFO；高优先级 RT 抢占低优先级 RT；同优先级 RT 唤醒只置 `need_resched`，不互相抢占。

### 状态转换与预算

- 所有 READY 写入口集中到 `task_make_ready()`：创建、定时唤醒、kthread 等待者、wait_queue 唤醒、`task_wake`、`task_wake_process` 都走这一入口，保证入队只发生一次。
- `task_schedule_irq()`：EXIT/BLOCK 先 `rt_dequeue(prev)`；yield/tick 走 `task_make_ready(prev)`；fallback 和 next 变 RUNNING 走 `task_make_running()`。
- RT 不再消费 4 tick 固定片：只有 `!prev->rt` 才递减 `slice_left`；RT 的 `tick_defer = need_resched ? 0 : 1`，一直跑到 block/yield、预算耗尽或被更高 RT 抢占。
- `task_set_rt()` 对 READY 任务立刻入队；`task_set_rt_budget()` 重置预算后入队；`task_priority_set()` 对已入队 RT 先摘链、改优先级、再入队。
- throttle 路径：`task_rt_budget_charge()` 预算耗尽时摘链；`task_rt_budget_tick()` 补满后，若任务 READY 则重新入队并置 `need_resched=1`。throttle 期间任务不在任何 RT 队列里。
- `task_terminate_threads()` 置 ZOMBIE 前摘链；`task_zero()` 开头也摘链，防止槽被复用后残留旧链。

### RT bench 验收

- `task_rt_queue_audit()` 在普通构建也参与链接，Q 页和 RT bench 共用；检查 4 级头尾、双向链、`rt_mask`、`rt_queued`、`rt_prio` 和 READY 状态，返回 0 表示一致。
- `RT_QUEUE_TEST=1` 时额外创建 priority 1 的 `rtlow`，与 priority 0 的 `rtctl` 同跑；`rt_report()` 输出 `qerr` 与 `low_ticks`。
- 队列测试：`RT_STAT bg=4 periods=1000 lat_n=1000 lat_max_us=139 lat_p99_us=70 jitter_max_us=7081 exec_max_us=1866 miss=0 overrun=0 budget_overrun=0 throttle=0 wake_miss=0 sleep_fail=0 late=0 wresched=2011 switches=3024 qerr=0 low_ticks=1010 fifo=1 fifo_a=1 fifo_b=2 pick_max=105855 pick_avg=5437 pick_n=3000 cyc_us=3431 calib=1`。priority 0 控制任务在 priority 1 RT 存在时仍零 deadline miss，低优先级 RT 实际运行 1,010 tick，队列审计无结构错误；同优先级 `rtfifoA/rtfifoB` 按创建顺序先 A 后 B 运行。
- 预算越界测试：`RT_BUDGET=1 RT_WORK_US=3000`，`RT_STAT bg=4 periods=1000 lat_n=1000 lat_max_us=152 lat_p99_us=60 jitter_max_us=3988 exec_max_us=3146 miss=0 overrun=1000 budget_overrun=1000 throttle=1000 wake_miss=0 sleep_fail=0 late=0 wresched=2011 switches=3024 qerr=0 low_ticks=1010 fifo=1 fifo_a=1 fifo_b=2 pick_max=158136 pick_avg=5899 pick_n=3000 cyc_us=3430 calib=1`。每个周期预算耗尽都被摘链并 throttle，下一周期补满后重新入队；`qerr=0`、`miss=0`，说明摘链/补队没有破坏头尾或位图，FIFO 探针也没有被预算路径打乱。
- 选任务 TSC 统计在正式周期前重置，排除启动页和校准；队列测试 `pick_avg=5,437` 周期（约 1.5 µs），`pick_max=105,855` 周期（约 31 µs）。QEMU TCG 下 max 受宿主调度抖动影响，只作路径量级证据。
- 演示页遵守主画面字母键规则：按 `Q`（扫描码 `0x10`）进入 `AEVUM // REAL-TIME READY QUEUE`，再按 `Q` 返回。页面是双线框仪表盘：左上 4 级队列表 `LANE / BIT / READY / HEAD / TAIL / LOAD`，右上 `FIFO BURST` 两张任务卡 `qrtA #1`、`qrtB #2`，中部 `DISPATCH TRACE` 画出 `[P1 A #1] ==> [P1 B #2] ==> [HEAD] ==> [RUN] ==> [EXIT]`，底部 4 级位图、`QUEUED/16`、`ERR`、`SWITCHES` 脉冲条和 `FIFO SLOTS`。进入时创建两个 priority 1 动态 kthread，各自记录序号后退出，`FIFO A 1 / B 2 / OK`；普通构建截图时活队列已排空，A/B 证据保留在突发卡、轨迹和槽位行。普通构建截图 `p13-q.png`，返回主画面截图 `p13-q-return.png`。`rtbench.c` 不再自建独立 VGA 页，只保留串口 `RT_STAT`。
- 首轮 RT（`RT_BG_TASKS=4`，无队列测试）`miss=0 overrun=1`；该次 `overrun` 是单个工作周期超出 2ms 预算，不是 deadline miss，`budget_overrun=0`。

### 构建与体积

- RT 队列测试 `kernel.bin=42,468B`；预算越界测试 `kernel.bin=42,692B`；首轮 RT `kernel.bin=41,828B`。RT 构建不含完整机械臂页面和独立 RT 页，仍远低于镜像上限。
- 普通构建 `kernel.bin=97,448B`、`text=97,182`、`data=232`、`bss=17,660`；`__bss_start=0x97CC0`、`__bss_end=0x9C1BC`。Q 页和两个探针 kthread 在普通构建真实参与；新版双框仪表盘比上一版 Q 页 `95,656B` 增加 1,792B，BSS 总量不变。
- 上一版 Q 页已把 BSS 推到 `0x9C1DC`，越过 `AEVUM_KERNEL_END=0x9C000` 476B；本轮把 boot 第二段从 96 扇区扩到 104、总扇区 224→232，`AEVUM_KERNEL_END` 改为 `0x9D000`，`kernel.bin` 上限改为 118,784B；BSS 余 `0xE44`（3,652B），镜像余 21,336B。`boot.asm`、`kernel.ld`、`config/memory.h`、`Makefile` 四处口径一致。
- clean 普通构建 SHA-256：kernel `a432f519d6a302dfb4d72d309356de56d3fd4a1af310e6541e467219a20e5e9c`、boot `c262d6b94b2df8e95d70de305f4ee790510ac6ebff6a8bc8af69b8baa8939134`、disk `8fed0d10414a56aa2701d008c006295abcb38e0f4603c320e387a641014e1577`。
- 普通 QEMU 启动到原机械臂页面：`N-DOF Planar Arm`、`PIT 100Hz`、`TASK SCHED 3/31`、`mode AUTO`，无 panic。普通构建没有常驻 RT 任务，`rt_mask` 平时为 0；按 `Q` 时两个 priority 1 kthread 会短暂进入 RT 队列，记录 A=1/B=2 后退出，页面保留突发卡、轨迹和槽位证据。

### 边界

- 只做 RT 就绪队列，没有改 fair 的入队/出队、权重、`min_vruntime` 或 4 tick 片；fair 仍是 16 槽线性扫描。
- P13.1 本身没有 APIC/HPET one-shot、硬 CBS 截断、多核 per-CPU 队列、RT 组调度、deadline 继承或优先级天花板；这些由后续 P13.2 单独接入。

## P13.2 LAPIC one-shot 与 2ms 硬截断

P13.2 在 P13.1 的 RT 队列上补“真正在 2ms 处抢占并摘链”的定时源。选择 LAPIC timer 做 one-shot 执行器，HPET 作为参考设备；PIT 100Hz 仍只负责逻辑 tick、`task_rt_budget_tick()` 和 fair 的 4 tick 片，不参与 2ms 截断。

### 硬件路径与页表

- 新增 `include/arch/x86/lapic.h`、`arch/x86/cpu/lapic/lapic.c`，`Makefile` 加入编译。
- 内核原先只恒等映射 `0..4MB`；新增 `0x15000` 页表，PDE index `0x3FB`，恒等映射 `0xFEC00000..0xFF000000`，覆盖 IOAPIC、HPET、LAPIC。`address_space_create_user` 和 clone 都把同一个 PDE 复制进用户页目录，切到用户 CR3 后内核仍能访问 LAPIC/HPET。
- IDT 新增 `0x30` 门，`loader.asm` 新增 `lapic_timer_stub`（`SAVE_CTX 0,0x30`）。LAPIC EOI 只写 `0xFEE000B0`，不走 PIC。
- `lapic_timer_init()` 在 `interrupt_init()` 末尾调用：CPUID APIC 检查、IA32_APIC_BASE MSR `0x1B`、SVR/TPR、LVT timer、EOI；失败则 RT 预算回退 PIT one-shot。当前 QEMU 快照：`LVTT=0x30 one-shot Fixed vec48`、`DCR=0x3 divide-by-16`、`SPIV=0x1ff APIC enabled`。

### 校准

- 首版用 HPET capability period 直接算 `ticks_per_ms`，QEMU 下读出约 62,800 tick/ms，但 1ms 计数实际约 2ms；改用 HPET 主计数器做 10ms 窗口后仍有约 2.5× 偏差。根因是 QEMU 的 HPET 声明周期/主计数器频率与 PIT 实际节拍不一致，不能直接当权威时基。
- 现版本改为两级校准：开机用 PIT 通道 0 的 10ms one-shot 数 LAPIC 倒计数；RT bench 在 TSC 已用 PIT tick 校准后，再调用 `lapic_timer_recalibrate(cycles_per_us)`，用 10ms TSC 窗口重测 `ticks_per_ms`。
- 校准后立刻做一次“屏蔽 LVT、只让 TCCR 倒计数到 0”的 1ms 验证；RT bench `RT_STAT start` 输出 `one_ms_us=1000`。HPET 仍被启用并作为参考设备，但不再单独决定 LAPIC 计数。
- 计数写入修正：`lapic_timer_arm_us()` 的 count 必须是 `(us * ticks_per_ms) / 1000`；首版误写成 `us * ticks_per_ms`，1ms 被装成约 1 秒，`servo/hard` 全 0。

### 预算状态机

- `interrupt_arm_rt_budget(budget_us, rest_us)`：LAPIC 可用时不再改 PIT 相位；`remaining_us=budget_us`，先装 1ms。`rest_us` 保留给 PIT fallback。
- `interrupt_lapic_event()`：每次 1ms 事件递减 `remaining_us` 并重装；最后一次停止 LAPIC 并返回 1。2ms 预算对应两次事件：1ms 伺服、2ms 硬截断。
- `task_schedule_irq()` 的 vector `0x30` 分支：LAPIC EOI，不推进 `tick_total`、不做 vruntime/slice 记账；非最后事件调用 `task_rt_budget_expire()`，最后事件调用 `task_rt_budget_force_expire()`，强制置 `rt_throttled`、`rt_dequeue()`、`need_resched=1`。
- `task_rt_budget_end()` 末尾调用 `interrupt_disarm_rt_budget()`，避免工作完成后的打印/截止检查被预算定时器算入。
- 统计：`servo`、`hard`、`armn`、`gap_us`、`fgap_us`、`cut_us`、`early`、`ifoff`；`gap_us` 是相邻 LAPIC 事件最大间隔，`cut_us` 是从 arm 到强制摘链的墙钟时间。

### RT bench 验收

构建：

```sh
make clean BUILD=build-rt
make all BUILD=build-rt DEFS="-DAEVUM_RT_BENCH -DRT_BG_TASKS=4 -DRT_PERIODS=1000 -DRT_BUDGET=1 -DRT_WORK_US=3000 -DRT_BUDGET_ONESHOT=1"
```

QEMU：

```sh
qemu-system-i386.exe -m 32 -drive format=raw,file=disk.img \
  -display none -serial file:p132-rt.log -monitor none \
  -icount shift=auto,align=off,sleep=off
```

`-icount` 是验收条件的一部分：默认 QEMU TCG 用宿主主循环投递 LAPIC timer，IRQ 会被拖到 TB/主循环边界，实测 `gap_us` 仍在 3ms 级、`hard` 只有 0~192；这是 QEMU 默认时钟模型，不是 LAPIC 计数错误。`-icount` 下虚拟时钟推进和中断边界确定，才能把 1ms/2ms 事件稳定投递。

最终一次 1000 周期、`bg=4` 的 `RT_STAT`：

`RT_STAT start bg=4 hz=100 period_us=10000 enforce=1 oneshot=1 lapic=1 tmr_ticks_ms=61375 budget_us=2000 work_us=3000 deadline_us=10000 periods=1000 calib=1 cyc_us=982 one_ms_us=1000`

`RT_STAT bg=4 periods=1000 lat_n=1000 lat_max_us=7 lat_p99_us=0 jitter_max_us=10368 exec_max_us=10183 miss=1000 overrun=1000 budget_overrun=1000 throttle=1000 servo=2000 hard=1000 armn=1000 gap_us=1000 fgap_us=1000 cut_us=2000 early=0 ifoff=0 lapic=1 wake_miss=0 sleep_fail=0 late=0 wresched=1001 switches=4005 qerr=0 pick_max=3912 pick_avg=725 pick_n=4000 cyc_us=982 calib=1`

判读：

- `armn=1000`、`servo=2000`、`hard=1000`：每个 10ms 周期 arm 一次，1ms 伺服两次，2ms 硬截断一次。
- `gap_us=1000`、`fgap_us=1000`、`cut_us=2000`：相邻事件 1ms，arm 到强制摘链 2ms，不再是 tick 记账的 3ms。
- `early=0`、`ifoff=0`：1ms 事件没有提前判定预算耗尽，arm 时 IF 已开。
- `qerr=0`：强制摘链后 4 级头尾/位图/双向链仍自洽。
- `miss=1000`、`overrun=1000`、`exec_max_us=10183` 是**墙钟**口径：3ms 工作在 2ms 被摘链，直到下一个 10ms tick 才解 throttle；函数返回时 TSC 已越过 3ms，所以墙钟 exec 记 10ms 级，deadline 也记 miss。它们不是“2ms 内停止执行”的证据，P13.2 的截断证据是 `cut_us=2000` + `hard=1000` + `servo=2000`。
- `pick_avg=725` 周期（约 0.74µs，按 `cyc_us=982`）、`pick_max=3912` 周期（约 4µs）只是 `-icount` 下的路径量级，不作硬实时上界。

### 构建与体积

- 普通 clean 构建：`kernel.bin=98,760B`（193/232 扇区），`text=98,494`、`data=232`、`bss=17,724`；`__bss_start=0x981E0`、`__bss_end=0x9C71C`，`AEVUM_KERNEL_END=0x9D000`，BSS 余 `0x8E4`（2,276B），镜像余 20,024B。
- RT bench 构建：`kernel.bin=44,036B`、`text=43,771`、`data=228`、`bss=17,528`。
- 新增代码/页表主要增加 text 约 1,312B 和 LAPIC 的静态状态；普通 BSS 仍留有 2KB 余量。

### Q 页

- Q 页仍由 `app/arm/render/render.c` 绘制，不新建独立 VGA 页。底部框从 `rtq_box(1,15,78,5)` 改为 `rtq_box(1,15,78,6)`，给 row19 的 `TIMER/SERVO/HARD` 留出行内空间，row20 保留下边框，避免上一版“底框开口”。
- row19 显示 `TIMER LAPIC 1MS / HPET REF`、`SERVO`、`HARD`；普通构建没有常驻 RT 任务，这两个数字通常为 0，能力行仍显示 LAPIC 已就绪。
- 截图：`p132-normal.png`、`p132-q.png`、`p132-q-bottom.png`。

### 边界与风险

- 默认 QEMU（无 `-icount`）的 LAPIC IRQ 投递仍受宿主/TB 边界影响，`hard` 远低于 1000；验收必须带 `-icount`，或在真实硬件上复测。不能把默认 QEMU 的 `gap_us≈3ms` 当作 LAPIC 硬件精度。
- 只做单核；没有 IOAPIC 路由、HPET comparator 硬定时、多核 per-CPU LAPIC、RT 组调度、deadline 继承或优先级天花板。
- LAPIC 不可用时回退 PIT one-shot，但本轮未在禁用 LAPIC 的构建里重跑 PIT fallback；该路径仍是旧实现。
- `miss/overrun/exec_max` 是墙钟口径，会包含 throttle 到下一 tick 的时间；不能单独作为 2ms 截断证据。
- 全量回归未重跑：P5.3 100 轮 fork/wait、P11.5 duel、P11.10/11 RT、P12.1 ramfs 都未在本轮重新执行；本轮覆盖 RT bench、Q 页和普通主页面启动。
- P13.2 已提交；`p132-*.png/.ppm` 截图仍未跟踪，构建产物按仓库惯例随提交更新。

## P13.3 RT 预算契约与背景负载矩阵

P13.3 不改调度算法，目标是把 P13.2 的 2ms 硬截断从“`-icount` 下单次通过”变成可重复的统计契约：截断前后分段计时，作业在 throttle 后补跑剩余工作，再用 bg=2/4/8 矩阵检查队列和预算路径没有被背景负载打乱。

### 统计口径

- `preempt`：`task_rt_budget_force_expire()` 调用次数，与 `hard` 同源；本矩阵三级均为 1000。
- `cut_n`：`rtbench` 实际观察到“截断后返回”的作业数；本矩阵三级均为 1000。
- `cut_us`：`interrupt_rt_cut_us()` 给出的 arm 到硬截断的 TSC 时长；本矩阵三级均为 2000。
- `post_max_us` / `post_avg_us`：从硬截断 TSC 到作业函数返回的墙钟，包含 throttle 到下一个 10ms tick 的等待；因此是 9ms 级，不是“截断后 CPU 执行时间”。
- `after_max_us` / `after_avg_us`：作业恢复后、本次返回前实际执行的 TSC 时间；`task_rt_budget_charge()` 只在 `rt_preempted=1` 时累计，`task_rt_budget_begin()` 每周期清零。本矩阵三级均为约 999µs，证明 3ms 作业在 2ms 被截断后确实补跑了剩余 1ms。
- `exec_wall_over`：旧的 `overrun` 改名，仍表示墙钟口径下作业执行超过 2ms 预算；`miss` / `exec_max_us` 仍是 3ms 工作对 10ms deadline 的墙钟结果，本矩阵为 1000 / 11ms 级，属于预期，不是截断失败。

### 代码改动

- `arch/x86/cpu/lapic/lapic.c` / `include/arch/x86/lapic.h`：保存校准得到的 `cycles_per_us`，新增 `lapic_timer_cycles_per_us()`。
- `arch/x86/cpu/interrupt/interrupt.c` / `include/arch/x86/interrupt.h`：硬截断事件记录绝对 TSC，新增 `interrupt_rt_cut_tsc()`、`interrupt_rt_cut_us()`。
- `kernel/task/task.c` / `include/kernel/task.h`：`task_struct` 增加 `rt_after_cut_cycles`、`rt_preempted`；新增 `rt_preempt_total`；`task_rt_budget_charge()` 在 `rt_preempted` 时累计实际执行周期，`task_rt_budget_begin()` 清零，`task_rt_budget_force_expire()` 置位并计数；新增 `task_rt_budget_preempt_total()`、`task_rt_budget_after_cut_cycles()`。
- `app/rtbench/rtbench.c`：新增 `cut_jobs`、`post_cut_sum_us/max`、`after_cut_sum_us/max`；输出 `preempt`、`cut_n`、`post_max_us`、`post_avg_us`、`after_max_us`、`after_avg_us`。`rt_work()` 改为只累计不超过 1ms 的循环间隔，超过 1ms 视为 throttle 挂起，不计入 CPU 工作量；这样不依赖绝对起点，也不会把 8ms 级等待算成工作。
- `app/arm/render/render.c`：Q 页 row19 改为 `TIMER LAPIC 1MS  CUT <us>  SERVO <n>  HARD <n>`，`CUT` 用 `interrupt_rt_cut_us()`。

### 背景负载矩阵

构建命令统一为：

```sh
make all BUILD=build-rt-bgN DEFS="-DAEVUM_RT_BENCH -DRT_BG_TASKS=N -DRT_PERIODS=1000 -DRT_BUDGET=1 -DRT_WORK_US=3000 -DRT_BUDGET_ONESHOT=1"
```

QEMU 统一带 `-icount shift=auto,align=off,sleep=off`，串口日志保存在 `tests/kernel/results/2026-11-28/`。

| bg | hard | cut_n | cut_us | post_avg_us | post_max_us | after_avg_us | after_max_us | lat_max_us | qerr | pick_avg |
|---|---|---|---|---|---|---|---|---|---|---|
| 2 | 1000 | 1000 | 2000 | 9099 | 9100 | 999 | 999 | 7 | 0 | 635 |
| 4 | 1000 | 1000 | 2000 | 9180 | 9181 | 999 | 999 | 7 | 0 | 919 |
| 8 | 1000 | 1000 | 2000 | 9360 | 9362 | 998 | 999 | 32 | 0 | 1193 |

三级都保持 `servo=2000 armn=1000 gap_us≈1000 fgap_us=1000 cut_us=2000 early=0 ifoff=0 wake_miss=0 sleep_fail=0`。bg=8 的 `lat_max_us` 从 7µs 升到 32µs、`pick_avg` 从 641 周期升到 1193 周期，是 8 个背景任务把 RT 作业挤出 CPU 后的路径量级上升；`after_avg` 仍为 998µs，说明补跑剩余 1ms 没有被背景负载破坏。

### 构建与体积

- 普通 clean 构建：`kernel.bin=98,952B`、`text=98,677`、`data=232`、`bss=17,820`；`__bss_start=0x982A0`、`__bss_end=0x9C83C`，`AEVUM_KERNEL_END=0x9D000`，BSS 余 `0x7C4`（1,988B）。
- RT bench bg=2：`text=44,280`、`data=228`、`bss=17,624`；bg=4 `text=44,264`；bg=8 `text=44,269`。相对 P13.2 的 43,771 增加约 0.5KB 统计代码。
- `kernel.bin` 和 `disk.img` 按仓库惯例随提交更新；`kernel.bin` 当前是 normal 构建。

### Q 页

- 仍由 `app/arm/render/render.c` 绘制，row19 现在显示 `TIMER LAPIC 1MS / CUT <us> / SERVO / HARD`；普通构建没有 RT 预算活动，`CUT` 为 0。
- 截图：`p133-normal.png`、`p133-q.png`，同步归档到 `tests/kernel/results/2026-11-28/`。

### 边界与风险

- `post_*` 是墙钟，包含 throttle 等待；`after_*` 是恢复后的实际执行时间。两者不能混用，也不能用 `post_avg≈9ms` 否定 2ms 截断。
- `miss=1000`、`exec_wall_over=1000`、`exec_max_us≈11ms` 是“3ms 工作 + 2ms 预算 + 10ms deadline”的预期墙钟结果；截断证据仍是 `cut_us=2000`、`hard=1000`、`cut_n=1000`。
- 矩阵只覆盖单核、`-icount`、bg=2/4/8；没有 IOAPIC、多核 per-CPU LAPIC、RT 组调度、deadline 继承或优先级天花板。
- 默认 QEMU 无 `-icount` 时 LAPIC IRQ 投递仍受 TCG 主循环边界影响，`gap_us≈3ms`、`hard` 很低，不作为本矩阵验收。
- 全量回归未重跑：P5.3、P11.x、P12.1 未在本轮重新执行；本轮覆盖 RT 矩阵、Q 页、普通主页面启动。

## P13.4 可调度负载、2.1ms 边界与 Linux 对照

P13.3 的矩阵只证明“过载时能截断”。P13.4 把工作降到预算内，目标变成“可调度时零截断、零 miss”：`work=1500µs < budget=2000µs`，仍用 10ms 周期、10ms deadline、LAPIC 1ms one-shot，bg=2/4/8 各 1000 周期。随后用 `work=2100µs` 验证截断只在超过 2ms 时发生。

### 可调度基线

| bg | servo | hard | cut_n | lat_max_us | lat_p99_us | jitter_max_us | exec_max_us | miss |
|---|---|---|---|---|---|---|---|---|
| 2 | 1000 | 0 | 0 | 7 | 0 | 102 | 1500 | 0 |
| 4 | 1000 | 0 | 0 | 7 | 0 | 184 | 1500 | 0 |
| 8 | 1000 | 0 | 0 | 8 | 0 | 364 | 1500 | 0 |

三级都保持 `exec_wall_over=0 budget_overrun=0 throttle=0 preempt=0 cut_us=0 post_*=0 after_*=0 early=0 ifoff=0 wake_miss=0 sleep_fail=0 qerr=0`。`p99=0` 是“低于 1µs 统计粒度”，不是绝对零；`exec_max=1500` 说明 1.5ms 工作完整跑完，没有被 2ms 截断。bg=8 的 `pick_avg` 从 634 升到 784 周期，`lat_max` 仍为 8µs。

### 2.1ms 边界

| bg | hard | cut_n | cut_us | post_avg_us | after_avg_us | after_max_us | exec_max_us | miss |
|---|---|---|---|---|---|---|---|---|
| 2 | 1000 | 1000 | 2000 | 8203 | 99 | 100 | 15257 | 1000 |
| 4 | 1000 | 1000 | 2000 | 8281 | 99 | 99 | 10282 | 1000 |
| 8 | 1000 | 1000 | 2000 | 8460 | 99 | 99 | 10462 | 1000 |

`cut_us=2000`、`after≈99µs` 证明 2.1ms 作业在 2ms 被摘链，恢复后只补跑剩余约 0.1ms。`post≈8.2~8.5ms` 是 throttle 到下一个 10ms tick 的等待；`miss=1000`、`exec_max≈10.3~10.5ms` 是“2ms 预算 + 10ms deadline”的墙钟结果。bg=2 的 `post_max=13256`、`exec_max=15257` 是单次 QEMU 宿主调度尾样本，不改变截断结论。

### Linux 同口径对照

Linux 侧复用 `tests/kernel/linux` 的 i386 v6.18 镜像（`CONFIG_HZ=100`、`CONFIG_HZ_PERIODIC=y`、`CONFIG_HIGH_RES_TIMERS=n`、`CONFIG_NO_HZ=n`、`CONFIG_PREEMPT_NONE=y`、`CONFIG_SMP=n`），在 `bench.c` 新增 `bench_policy=rtlat`：父进程 `SCHED_FIFO 99` 用 `clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME)` 做 10ms 绝对周期，后台任务保持 `SCHED_OTHER`，每次忙等 1500µs，3 次取中位数。

| bg | lat_max_us | lat_p99_us | jitter_max_us | exec_max_us | miss |
|---|---|---|---|---|---|
| 2 | 9946 | 9756 | 373 | 1693 | 1000 |
| 4 | 9777 | 9396 | 321 | 1757 | 1000 |
| 8 | 10686 | 9837 | 1205 | 1569 | 1000 |

- 同口径 bg=4：Aevum `lat_p99=0µs`、`lat_max=7µs`、`jitter_max=184µs`、`miss=0`；Linux `lat_p99=9396µs`、`lat_max=9777µs`、`jitter_max=321µs`、`miss=1000`。
- Linux 的延迟不是调度器选错任务，而是 100Hz tick 量化：1500µs 工作加约 9.4ms 唤醒延迟已经越过 10ms deadline，所以三级 `miss=1000`，`cut_n=0`（Linux 没有 Aevum 的 CBS 预算截断）。
- CPU 份额旧数据仍接近：Aevum A1 4 任务 `52.80/26.40/13.60/7.20`，Linux CFS 4 任务 `53.34/26.64/13.25/6.74`，最大差约 0.9 个百分点。Aevum 的优势是单核周期任务的唤醒确定性，不是通用吞吐或功能覆盖。
- 本轮 Linux 不是 PREEMPT_RT，也没有 high-res；要测 Linux 硬实时上限，需要另建 PREEMPT_RT + high-res 镜像，不能把这组数当成 Linux 的最优值。
- 仍未覆盖：IOAPIC 路由、多核 per-CPU LAPIC、优先级继承/天花板、PIT fallback 回归、真实硬件。

证据：`tests/kernel/results/2026-11-28/p134-matrix.md`、`p134-*.log`、`linux-rtlat-bg*-r*.log`；Linux 基准源码 `tests/kernel/linux/bench/bench.c`，矩阵脚本 `tests/kernel/linux/rtlat-matrix.sh`。

## P13.5 RT 互斥锁与优先级继承

P13.4 只覆盖无锁周期任务。P13.5 补一个最小的 RT 互斥锁，验证经典优先级反转：低优先级 RT 持锁，中优先级 RT 抢占 CPU，高优先级 RT 等待锁。没有继承时，高优先级会被中优先级拖住；有继承时，持锁者临时升到等待者的优先级，先释放锁。

### 实现

- 新增 `include/kernel/rt_mutex.h`、`kernel/sync/rt_mutex.c`，`Makefile` 的 `SRCS` 加入 `kernel/sync/rt_mutex.c`。
- `struct rt_mutex`：`owner`、`wait_queue waiters`、`lock_count/wait_count/boost_count/restore_count`、`pi` 开关。
- `rt_mutex_lock()`：无 owner 直接取锁；有 owner 且启用 PI 时先 `task_rt_mutex_boost(owner, current_priority)`，再 `task_block_on(&waiters, rt_mutex_free, ...)`；owner 解锁与进入等待之间的丢唤醒由 `ready` 回调兜住。
- `rt_mutex_unlock()`：清 owner、按 ticket FIFO 唤醒一个等待者、恢复 owner 的基准优先级；递归加锁返回 -2。
- `struct task_struct` 增加 `base_priority`、`pi_priority`、`pi_boosted`；`priority` 是有效调度优先级。`task_priority_set()` 改基准值，若正被 PI 提升则仍取 `min(base, pi)`；`task_rt_mutex_boost/restore()` 负责摘链、改优先级、READY 重入队。
- PI 只对 `rt` 类 owner 生效；fair 任务不参与 RT 队列提升。

### 验收夹具

`app/rtbench/rtbench.c` 新增 `RT_PI_TEST` 和 `RT_PI_ENABLE`：

- `pilow`（RT 3）先拿锁，记录 `low_lock=1`，然后阻塞等 `pi_go`。
- `pimed`（RT 1）在 `pi_go` 后 CPU-bound 至多 3 个 PIT tick。
- `rtctl`（RT 0）唤醒 `pilow`、创建 `pimed`，然后自己拿锁；记录从调用 `rt_mutex_lock()` 到返回的 TSC。
- 构建：`BUILD=build-p135-nopi|pi`，`DEFS="-DAEVUM_RT_BENCH -DRT_PI_TEST=1 -DRT_PI_ENABLE=0|1 -DRT_BG_TASKS=0"`；QEMU 不带 `-icount` 也可以，因为夹具只依赖 PIT tick 和 TSC 比值。
- 输出：`PI_STAT pi=... rc=... wait_us=... low_lock=... low_p=... med_ticks=... locks=... waits=... boost=... restore=...`。

### 三次结果

| pi | wait_us（r1/r2/r3） | med_ticks | boost | restore | low_p |
|---|---|---|---|---|---|
| 0 | 36,303 / 38,406 / 37,993 | 3 | 0 | 0 | 3 |
| 1 | 7,552 / 7,945 / 7,858 | 0 | 1 | 1 | 3 |

- 无 PI：`pimed` 在 `rtctl` 阻塞后连续跑 3 个 tick，`pilow` 被压到中优先级任务之后；`rtctl` 等到约 36~38ms 才拿到锁。
- 有 PI：`pilow` 被提升到 RT 0，`pimed`（RT 1）一次都没有运行；`pilow` 跑完 1.5ms 临界区、解锁，`rtctl` 约 7.6~7.9ms 返回。等待压到无 PI 的约 1/4.8。
- `wait_us` 包含 QEMU 调度、TSC 读数和唤醒路径开销，不是纯临界区的 1.5ms；结论以 `med_ticks=0/3` 和 `boost/restore=1/0` 为准。
- 两种构建的主循环 `RT_STAT` 都完成 1000 周期，`miss=0 qerr=0`；PI 夹具没有破坏 RT 队列不变量。

### 构建与体积

- 普通 clean：`kernel.bin=99,048B`、`text=98,795`、`data=232`、`bss=18,044`；`__bss_start=0x98300`、`__bss_end=0x9C97C`，`AEVUM_KERNEL_END=0x9D000`，BSS 余 `0x684`（1,668B）。
- 相对 P13.4 的 98,952B，普通镜像 +96B；BSS +224B，来自 16 个任务槽各 +14B（`base_priority/pi_priority/pi_boosted`）和互斥锁相关状态。
- RT 夹具镜像 `kernel.bin≈45.4KB`（`AEVUM_RT_BENCH` 裁掉机械臂应用），不是普通镜像体积。

### 边界与风险

- 只实现单层持锁的 PI；没有嵌套锁、优先级天花板、死锁检测、递归锁、用户态 mutex 系统调用或 PI 链。
- 只提升 RT owner；fair owner 不参与 RT 队列，提升它没有调度意义。
- 夹具用内核任务，不是 ring3；没有验证用户态 futex/mutex ABI。
- `task_priority_set()` 的 base/effective 语义只在 RT 路径验证；fair 任务仍按原权重规则。
- 仍为单核、QEMU/TCG；没有 SMP per-CPU 锁、IOAPIC、真实硬件或 PREEMPT_RT 对照。
- 全量回归未重跑：P5.3、P11.x、P12.1 未在本轮重新执行；本轮覆盖普通启动 smoke、PI 矩阵和 RT 主循环。

证据：`tests/kernel/results/2026-11-28/p135-matrix.md`、`p135-pi-r1..r3.log`、`p135-nopi-r1..r3.log`。

## P13.6 RT 互斥锁的立即优先级天花板

P13.5 的 PI 只在“高优先级已经来等锁”时才提升 owner；如果中优先级任务在 high 到达前就抢占持锁者，临界区仍会被拖长。P13.6 增加立即优先级天花板：owner 在拿锁当下就提升到调用方给出的静态 ceiling，不需要等待者先出现。

### 实现

- `struct rt_mutex` 增加 `ceiling`：`-1` 关闭，`0..3` 为立即天花板；`rt_mutex_init(m, pi, ceiling)` 同时支持等待者 PI 和天花板两种模式。
- `rt_mutex_lock()` 在无 owner、刚成为 owner 后检查 `ceiling >= 0 && ceiling < task_priority_get(0)`；满足时调用 `task_rt_mutex_boost(owner, ceiling)` 并记一次 `boost_count`。如果 owner 的基准优先级已经高于 ceiling，不重复提升。
- `rt_mutex_unlock()` 先恢复 owner 的 `base_priority`，再 `wait_queue_wake_one()`。P13.5 原顺序是先 wake 再 restore；PIT 可能在两者之间切到等待者，导致 `boost=1 restore=0`，P13.6 的三次矩阵暴露过这个窗口，现已修正。
- 两种模式都只支持单层持锁；递归锁仍返回 -2。
- 夹具新增 `RT_PI_MODE=0/1/2`：0 无继承，1 等待者 PI，2 立即天花板；`RT_PI_ENABLE` 保留为旧命令行兼容。`RT_PI_CEILING` 默认 0。`pilow` 拿锁后额外记录 `lock_p`，即拿锁瞬间的有效优先级。

### 验收夹具

- `pilow`（RT 3）拿锁，记录 `lock_p`，然后阻塞等 `pi_go`。
- `pimed`（RT 1）在 `pi_go` 后 CPU-bound 至多 3 个 PIT tick。
- `rtctl`（RT 0）唤醒 `pilow`、创建 `pimed`，自己调用 `rt_mutex_lock()`；记录等待 TSC。
- 构建：`BUILD=build-p136-m0|m1|m2`，`DEFS="-DAEVUM_RT_BENCH -DRT_PI_TEST=1 -DRT_PI_MODE=0|1|2 -DRT_PI_CEILING=0 -DRT_BG_TASKS=0"`；QEMU 不带 `-icount`。
- 输出：`PI_STAT mode=... pi=... rc=... wait_us=... low_lock=... lock_p=... low_p=... med_ticks=... locks=... waits=... boost=... restore=...`。

### 三次结果

| mode | 策略 | wait_us（r1/r2/r3） | lock_p | med_ticks | boost/restore | low_p |
|---|---|---|---|---|---|---|
| 0 | 无继承 | 39,061 / 33,239 / 40,162 | 3 | 3 | 0 / 0 | 3 |
| 1 | 等待者 PI | 7,661 / 9,856 / 11,519 | 3 | 0 | 1 / 1 | 3 |
| 2 | 立即天花板 | 7,078 / 9,083 / 8,374 | 0 | 0 | 1 / 1 | 3 |

- 无继承：`pimed` 在 `rtctl` 阻塞后连续跑满 3 tick，`rtctl` 约 33~40ms 才拿到锁。
- 等待者 PI：`pilow` 在 high 等锁时继承 RT 0，`pimed` 一次都没运行；`rtctl` 约 7.7~11.5ms 返回。
- 立即天花板：`pilow` 在拿锁当下就是 RT 0（`lock_p=0`），不必等 `rtctl` 来等锁；`pimed` 同样没有运行，`rtctl` 约 7.1~9.1ms 返回。
- `wait_us` 含 QEMU 调度、TSC 读数和唤醒路径开销，不是纯临界区 1.5ms；`lock_p=3/0`、`med_ticks=0/3` 和 `boost/restore` 才是协议生效的直接证据。
- 9 次主循环 `RT_STAT` 都完成 1000 周期，`miss=0 qerr=0`；mode1 r1 有 `exec_max_us=2595 exec_wall_over=1`，本构建 `enforce=0`，这是宿主调度墙钟抖动，不是 budget miss。

### 构建与体积

- 普通 clean 与 P13.5 相同：`kernel.bin=99,048B`、`text=98,795`、`data=232`、`bss=18,044`、`__bss_start=0x98300`、`__bss_end=0x9C97C`，BSS 余 1,668B。`rt_mutex`/RT 夹具只在 `AEVUM_RT_BENCH` 构建中可达，普通镜像文本和 BSS 没有增长。
- RT 夹具：`kernel.bin=45,700B`、`disk.img=1,474,560B`，三种 mode 相同。
- 普通 `disk.img` 做 8 秒启动 smoke，无 panic；串口仍输出 VGA 帧。

### 边界与风险

- 只做单锁、静态 ceiling；没有多锁嵌套、ceiling 自动推导、PI 链、死锁检测或用户态 mutex ABI。
- ceiling 是调用方给的常量，不校验“所有可能持锁者都低于 ceiling”；设错会人为压低 owner 之外的优先级关系，属于调用约定。
- 只对 RT owner 生效；fair owner 不参与 RT 队列，天花板不会改变 fair 调度。
- 夹具是内核任务，不是 ring3；仍为单核 QEMU/TCG，没有 SMP per-CPU 锁、IOAPIC 或真实硬件。
- 全量回归未重跑：P5.3、P11.x、P12.1 未在本轮重新执行。

证据：`tests/kernel/results/2026-11-28/p136-matrix.md`、`p136-mode0-r1..r3.log`、`p136-mode1-r1..r3.log`、`p136-mode2-r1..r3.log`。

## P13.7 RT 互斥锁的多锁嵌套 PI 链

P13.5/P13.6 只覆盖单锁：高优先级直接等 owner，owner 没有阻塞在内层锁。真实控制路径常见“外层状态锁 + 内层驱动锁”；如果 high 等外层锁，而外层 owner 正阻塞在内层锁，单层 PI 只提升外层 owner，内层 owner 仍可能被中优先级任务压住。P13.7 增加固定 2 层持锁栈和 `owner -> blocked_on -> 内层 owner` 的链式提升。

### 实现

- `task_struct` 增加 `pi_blocked_on`、`held_mutex[2]`、`held_mutex_depth`；`TASK_RT_MUTEX_HOLD_MAX=2`。按 16 个任务槽计算，新增 BSS 256B。
- 新增 `task_rt_mutex_hold/unhold/held_depth/set_blocked_on`：hold/unhold 必须 LIFO 成对；unhold 只在栈顶匹配时成功。`task_rt_mutex_restore()` 只在 `held_mutex_depth==0` 时恢复，避免内层解锁提前丢掉外层继承。
- 新增 `task_rt_mutex_boost_chain(task, priority, depth)`：先提升 task 本身，再沿 `task->pi_blocked_on` 提升内层 owner，最多 2 层；到第 2 个 owner 停止，不建图、不检测环。
- `rt_mutex_lock()`：无 owner 时先检查持锁深度 `<2`，再 push 到持锁栈；有 owner 时先 `self->pi_blocked_on=m`，再按 `m->chain` 走单层 boost 或链式 boost，然后 `task_block_on`，返回后清 `blocked_on`。递归锁仍返回 -2；第 3 把锁返回 -1。
- `rt_mutex_unlock()`：先按 LIFO `unhold`；只有 `held_mutex_depth==0` 才 restore，再 `wait_queue_wake_one()`。恢复不再依赖当前这把锁是否 pi/ceiling，避免“内层 PI 锁 + 外层普通锁”漏恢复。
- `struct rt_mutex` 增加 `chain`；`rt_mutex_init()` 默认 `chain=pi`，新增 `rt_mutex_set_chain()` 供夹具显式开关。P13.6 的单锁调用保持 3 参数不变。

### 验收夹具

- 两把锁 A（外层）和 B（内层），都是 `pi=1`、`chain` 可开关；`pimed`（RT 2）先拿 B，然后阻塞在 `chain_go`。
- `pilow`（RT 3）拿 A，再尝试 B；B 被 `pimed` 持有，`pilow` 阻塞，`pi_blocked_on=B`。
- `pburn`（RT 1）CPU-bound，最多 3 个 PIT tick；`pchainhi`（RT 0）等 A。
- `rtctl` 先让 `pburn` 占 1 tick，再同时放行 `pimed` 和 `pchainhi`。开启 chain 时 high 先拿 A 失败，提升 `pilow`，再沿 `pilow->pi_blocked_on` 提升 `pimed`，`pimed` 以 RT 0 先跑；关闭 chain 时只提升 `pilow`，`pburn` 继续压住 `pimed`。
- 构建：`BUILD=build-p137-c0|c1`，`DEFS="-DAEVUM_RT_BENCH -DRT_PI_CHAIN=1 -DRT_PI_CHAIN_ENABLE=0|1 -DRT_PI_TEST=0 -DRT_BG_TASKS=0"`；QEMU 不带 `-icount`。注意切换 `BUILD/DEFS` 前必须 `make BUILD=... clean`，否则 Makefile 不跟踪 DEFS，会复用旧对象。
- 输出：`PI_CHAIN_STAT chain=... rc=... high_rc=... done=... wait_us=... burn_ticks=... med_p=... low_p=... med_after=... low_after=... a_locks=... b_locks=... a_waits=... b_waits=... a_boost=... b_boost=... a_restore=... b_restore=...`。

### 三次结果

| chain | wait_us（r1/r2/r3） | burn_ticks | med_p | low_p | med_after | low_after | a_boost / b_boost | a_restore / b_restore |
|---|---|---|---|---|---|---|---|---|
| 0 | 23,656 / 24,259 / 24,099 | 3 | 2 | 0 | 2 | 3 | 1 / 1 | 1 / 1 |
| 1 | 3,606 / 3,402 / 3,444 | 0 | 0 | 0 | 2 | 3 | 2 / 1 | 1 / 1 |

- `chain=0`：high 只把 `pilow` 提到 RT 0；`pilow` 阻塞在 B，`pimed` 仍是 RT 2，`pburn`（RT 1）先跑满 3 tick。`med_p=2` 是“内层 owner 没被提升”的直接证据；high 约 23.7~24.3ms 才拿到 A。
- `chain=1`：high 等 A 时做了 2 次提升（`a_boost=2`：`pilow` 和 `pimed`），`pimed` 以 RT 0 先跑；`med_p=0`、`burn_ticks=0`；high 约 3.4~3.6ms 返回。
- `b_boost=1` 是 `pilow` 第一次等 B 时对 `pimed` 的等待者提升；`a_boost=2` 才是 high 等 A 时链式提升两个 owner。`a_restore/b_restore=1/1` 是两次最外层解锁（`pimed` 解锁 B、`pilow` 解锁 A）各恢复一次；high 没被提升，不产生 restore。
- 6 次主循环都完成 1000 周期，`miss=0 qerr=0`；c0 r3、c1 r3 出现 `exec_wall_over=1`，本构建 `enforce=0`，是宿主墙钟抖动，不是 budget miss。

### 构建与体积

- 普通 clean：`kernel.bin=99,208B`、`text=98,930`、`data=232`、`bss=18,300`、`__bss_start=0x983A0`、`__bss_end=0x9CB1C`，BSS 余 1,252B。相对 P13.6：`kernel.bin +160B`、`text +135`、`bss +256`；`task_struct` 字段和新后端函数在普通构建里也保留，不再被完全裁掉。
- RT 夹具：`kernel.bin=47,204B`、`disk.img=1,474,560B`，c0/c1 相同。
- 普通 `disk.img` 做 8 秒启动 smoke，无 panic；串口仍输出 VGA 帧。
- P13.6 回归（改核心后各重跑 1 次）：mode0 `wait_us=32,132 lock_p=3 med_ticks=3 boost/restore=0/0`；mode1 `9,767 lock_p=3 med_ticks=0 1/1`；mode2 `7,677 lock_p=0 med_ticks=0 1/1`，与 P13.6 区间一致。

### 边界与风险

- 固定 2 层，不是任意深度；第 3 把锁直接返回 -1，不阻塞、不排队。
- 链式提升只沿 `pi_blocked_on` 走一层，到第 2 个 owner 截断；不做环检测、死锁检测、锁图或等待图。
- 只覆盖 RT owner；fair owner 不参与 RT 队列。没有用户态 mutex/futex ABI、SMP per-CPU 锁、IOAPIC 或真实硬件。
- 持锁栈是每任务固定数组；任务异常退出/泄漏锁时没有自动清理，仍依赖调用方 LIFO 解锁。
- 全量回归未重跑：P5.3、P11.x、P12.1 未在本轮重新执行。

证据：`tests/kernel/results/2026-11-28/p137-matrix.md`、`p137-c0-r1..r3.log`、`p137-c1-r1..r3.log`、`p137-normal-smoke.log`、`p136-reg-m0/1/2.log`。

## P13.8 全量回归与两层锁压力

P13.5–P13.7 都在各自构建里验证，未合到普通镜像上连续跑。P13.8 不从 `3d35105` 直接加第 3 层锁，而是先做一遍回归：P5.3 的 100 轮 fork/wait、P11.x 阻塞与 EINTR/kill、P12.1 ramfs、P13.3/P13.4 RT 矩阵、P13.6 三模式，再补 1000 轮两层锁加解锁压力。P13.8 初测不是全绿：P11.7 稳定失败，P11.8/P12.1 被阻断；该阻塞项已在 P13.9 修复，下述失败记录保留为历史基线。

### 两层锁压力夹具

- `app/rtbench/rtbench.c` 增加 `RT_LOCK_STRESS`（默认 0）；三把 `RT_MUTEX_NO_CEILING`、`pi=0` 的 `rt_mutex` A/B/C，`out_i32()` 带符号输出。
- `rt_lock_stress_run()` 做 1000 轮 `A -> B` 加锁、`B -> A` LIFO 解锁；第 1 轮在持 A/B 时验证第 3 把锁返回 `-1`、乱序解 A 返回 `-1`；输出 `LOCK_STRESS`。
- `RT_BOOT` 改为 `P13.8`。构建：`BUILD=build-p138-lock`，`DEFS="-DAEVUM_RT_BENCH -DRT_LOCK_STRESS=1 -DRT_PI_TEST=0 -DRT_PI_CHAIN=0 -DRT_BG_TASKS=0"`；`kernel.bin=45,604B`，QEMU 不带 `-icount`。
- 3 次输出逐字一致：`loops=1000 err=0 third=-1 lifo=-1 depth=0 a_locks=1000 b_locks=1000 a_waits=0 b_waits=0 a_boost=0 b_boost=0 a_restore=0 b_restore=0`；每轮 `periods=1000 miss=0 qerr=0`。

### 通过的回归

- P5.3：普通镜像按 `S` 两轮，均 `round 100/100  first 5 ->5  live 1  state STRESS OK`、`PHYS 6/255 proc 1/12 AS 1/12 KSTK 1/12`，回到 `PID 4 LIVE stressA`。
- P13.3：bg=2/4/8 均 `servo=2000 hard=1000 cut_n=1000 cut_us=2000`，`post_avg_us=9099/9181/9361`、`after_avg_us=999`、`lat_max_us=14/7/8`、`qerr=0`。
- P13.4：1.5ms 组 `miss=0 hard=0 cut_n=0`、`exec_max_us=1500`、`lat_max_us=7/7/8`；2.1ms 组 `hard=1000 cut_n=1000 cut_us=2000`、`after_avg_us=99`、`post_avg_us=8199/8281/8461`。
- P13.6 三模式各 3 次，全部 `rc=0`：mode0 `wait_us=49,968/37,196/42,891 lock_p=3 med_ticks=3 boost/restore=0/0`；mode1 `8,803/10,364/11,984 lock_p=3 med_ticks=0 1/1`；mode2 `7,394/17,338/10,877 lock_p=0 med_ticks=0 1/1`。

### 失败：P11.7 join EINTR（P13.9 已修复）

- image3 连续 6 次独立启动都以 `exit 6 st 25` 退出；`25` 是 `.bad25`：`thread_join(worker)` 期望被 SIGCHLD 打断返回 `-3`，实际返回 `0`。
- userD（PID 7，slot 3）ADDRESS 页长期 `TASK READY P1`、`EXEC image 0`、`REAP1 6 img 3 a 0 e 0`、`io ..`。C 页仍有 `SLEEP b 18 w 14 tmo 16`、`IO b 11 w 8 tmo 1`、`WQ blk 11 one 8 all 0 dep 3`、`EINTR 7`，说明 P11.3/P11.6 路径基本工作，失败只在 P11.7 分支。
- 临时插桩（已回滚、未入库）显示 worker 已启动并先进入 ZOMBIE，父线程调用 join 时目标已退出；`sleep(20)` 子进程在 worker 结束前未得到调度。加长 worker 循环、`sched_yield` 等 DONE、worker `sleep(200)`、父进程先 `sleep(1)` 再 clone 都未通过；`yield` 版本还让 userD/spawn 同时 BLOCK。
- 倾向是 clone 后父线程未及时回用户态 join，或新 worker 在父线程 join 前被连续调度到退出；根因在调度/唤醒路径，不在 P13.7 锁代码。尚未定位到具体函数。
- image3 在 P11.7 处退出，P11.8 kill 与 P12.1 ramfs 未执行，本轮没有这两项的通过证据。

### 构建与体积

- 普通 clean：`kernel.bin=99,208B`、`text=98,930`、`data=232`、`bss=18,300`、`__bss_end=0x9CB1C`，BSS 余 1,252B，与 P13.7 完全一致；压力夹具默认关闭，不进入普通镜像。
- 普通 `disk.img` 8 秒启动 smoke 无 panic。

### 边界与风险

- P13.8 初测不能标记全绿；P11.7 是当时的阻塞项，P11.8/P12.1 未验证。P13.9 修复后已清除该阻塞项。
- RT 压力只覆盖无竞争的两层加解锁；有竞争、跨优先级和 3 层以上仍未覆盖。
- P13.9 已完成 join-EINTR 修复并补跑 P11.8/P11.9/P12.1，见下一节。

证据：`tests/kernel/results/2026-11-28/p138-regression.md`、`p138-lock-r1..r3.log`、`p138-p53-r1/r2.txt`、`p138-v-address.txt`、`p138-v-slotpage.txt`、`p138-c-page.txt`、`p138-exit-r1..r5.txt`、`p138-p133-bg2/4/8.log`、`p138-p134-1500-bg2/4/8.log`、`p138-p134-2100-bg2/4/8.log`、`p138-m0/1/2-r1..r3.log`。

## P13.9 join-EINTR 修复与 P11.8/P12.1 回填

P13.8 的 P11.7 失败不是单纯调度饿死，而是 join 的重查条件漏了“子进程已 ZOMBIE、但 SIGCHLD pending 已被默认 ignore 消费”的状态。P13.9 修 join、修 P11.8 的两处地址/投递错误，并把 P11.9 的 CPU-bound 异步用例改成自适应退出。

### P11.7 join 重查

- `process_thread_join_current()` 每轮重查循环先调用 `proc_has_zombie_child(self,0)`；存在未回收子进程即返回 -3，再执行 `process_signal_peek_current()`。这样即使 pending 已被消费，只要 worker 仍 ZOMBIE，第一次 join 仍按 EINTR 返回；父进程 `wait` 回收后第二次 join 返回 0。
- `task_create_thread_user()` 把新用户线程 `slice_left` 初始化为 1，而不是继承满片 4 tick。目的是让创建者在 worker 连续跑满一片前拿到 CPU 进入 join；kthread 路径不变。
- 实测修复过程中曾把新线程 `vruntime` 改成父当前值、把 worker 循环从 2000 加到更长、用共享标志让 worker 自旋等父 wait；这些都没有单独解决问题，已回退。最终只保留 join 重查 + 首片 1 tick。

### P11.8 两处投递错误

- 用户镜像所有 label 必须写成 `label - user_io_exec_start + 0x400000`。裸写 `sig_handler + 0x400000` 在最终内核链接后会把内核符号 `0x8209F` 再加一次用户基址，得到 `0x48209F`；`sigaction` 因 handler 不在用户 code VMA 返回 -1，子是 `exit 40`。修正后 `sig_handler` 为用户 VA `0x400CF0`。
- `process_signal_deliver_async()` 原调用 `process_signal_deliver(frame,sig,0)`。`EXC_DE` 定义为 `0u`，`proc_fault_skip_len()` 命中 `vector == EXC_DE && skip == 0` 提前返回，异步投递被误判为同步 #DE 失败，转走 `process_terminate_current()`；表现为 handler 地址正确但进程被 SIGSEGV 终止。改传 `0xFFFFFFFFu` 哨兵后进入 `SIGD/SIGT` 正常构造 frame。
- exec_io 的 handler 原用 `ret` 跳到 `proc_sigreturn_trampoline_va()`；该地址来自 `ring3.asm` 的 `user_sigreturn_trampoline`，在 exec_io 镜像同一偏移处是字符串数据，执行即 SIGSEGV。handler 改为 `add esp,4; eax=12; int 0x80` 直接 `sigreturn`；`add esp,4` 是因为 handler 入口 `esp=frame_addr`，signal frame 从 `frame_addr+4` 开始。

### P11.9 自适应异步循环

- 场景 9 先改成外层 100,000 次、内层 1,000 次，每轮检查 `0x401050`；handler 置 1 即 `exit(90)`，跑完未置位才 `.child_bad29`。
- 固定 200×2,000,000 有两个问题：太长会让 image3 在 P11.9 长时间 BLOCK；太短会在父进程 `sleep(20)` 后 `kill` 前跑完，落到 `.child_bad29`。自适应循环同时避开这两个时序，不改变“纯用户态、不发 syscall、只靠 PIT 返回投递”的语义。

### P12.1 fd 继承修正

- image3 在 P11.8 用过 pipe，fd 2/3 仍有残留；直接 `spawn(4)` 会让 image4 的 `open("hello.txt")` 返回 3，而 image4 断言 fd 2，失败 40。
- image3 在 spawn 前用 `eax=17 close` 循环关闭 fd 2..7，image4 恢复从 fd 2 分配；image4 的断言没有放宽。

### 构建与证据

- 普通 clean build：`kernel.bin=99,400B`、`text=99,124`、`data=232`、`bss=18,300`、`__bss_start=0x983A0`、`__bss_end=0x9CB1C`，BSS 余 1,252B；194/208 扇区，镜像余 7,096B。相对 P13.8 的 99,208B 增 192B。
- image3 `user_io_exec_start=0x813C0`、`user_io_exec_end=0x820FF`，共 3,391B，仍小于 4KB code VMA。
- 连续 5 次普通 QEMU 启动，V 页底部均为 `exit 6 st 0`；末次串口链含 `P11.3 IO OK`、`P11.6 WQ OK`、`P11.7 EINTR OK`、`P11.8 KILL OK`、`P12.1 RAMFS OK`。
- 证据：`p139-exit-r1..r5.txt`、`p139-spawn-r1..r5.txt`、`p139-image3-chain.log`、`p139-join-eintr-fix.md`。

### 边界

- pending 仍是进程级，没有 per-thread pending、信号排队、`sigprocmask` 或实时信号；P11.9 只覆盖单进程、单 handler。
- 本轮没有新增第 3 层锁，也没有改 P13.3/P13.4/P13.6/P13.8 的 RT 矩阵口径。
- exec_io 直接 `sigreturn` 是测试镜像对“没有自带 trampoline”的适配；内核仍按 signal frame 原契约工作，ring3 的 trampoline 路径未改。

## P13.10 join 修复后的全量回归复核

P13.9 改了 join 重查和新用户线程首片，P13.8 的非 P11 数据全部早于该改动，不能直接代表当前源码。P13.10 从 `7b52853` 重新 clean build，逐项复核 P5.3、P13.3、P13.4、P13.6、P13.8。

- P5.3 两轮均 `round 100/100 first 5 -> 5 STRESS OK`、`PHYS 6/255 proc/AS/KSTK 1/12`。
- P13.3 bg=2/4/8：`lat_max_us=7/30/16`，`post_avg_us=9099/9180/9360`，全部 `cut_n=1000 cut_us=2000 after_avg_us=999 qerr=0`。bg4 的 30µs 是单次宿主抖动，`post_avg` 与 P13.8 基本逐微秒一致。
- P13.4 1500µs 组全部 `miss=0 hard=0 cut_n=0 exec_max_us=1500`；2100µs 组全部 `cut_n=1000 cut_us=2000`，`post_avg_us=8199/8281/8460`，`after_avg_us=99`。
- P13.6 三模式各 3 次 `rc=0`：mode0 `wait_us=35,051/41,760/40,427 med_ticks=3 boost/restore=0/0`；mode1 `10,819/10,913/12,416 med_ticks=0 1/1`；mode2 `10,505/8,923/8,168 lock_p=0 med_ticks=0 1/1`。
- P13.8 两层锁 3/3 `loops=1000 err=0 third=-1 lifo=-1 depth=0 a_locks/b_locks=1000`，无等待、无 boost/restore。次级 RT `exec_max_us=1908/1972/1923`、`exec_wall_over=0/0/0`；距 2ms 预算仅约 30µs，列为余量风险。
- 最终恢复默认 clean build：`kernel.bin=99,400B`、`text=99,124`、`bss=18,300`；12 秒 smoke 无 panic。
- 边界：没有增加有竞争的两层锁、跨优先级竞争或第 3 层锁；P13.6 的 `wait_us` 是 QEMU 墙钟，判断以 `med_ticks/lock_p/boost/restore/rc` 为准。

证据：`tests/kernel/results/2026-11-28/p1310-regression.md`、`p1310-p53-r1/r2.txt`、`p1310-p133-bg2/4/8.log`、`p1310-p134-1500|2100-bg2/4/8.log`、`p1310-m0/1/2-r1..r3.log`、`p1310-lock-r1..r3.log`、`p1310-default-smoke.log`。

## P13.11 有竞争、跨优先级的两层锁矩阵

P13.8 的两层锁压力没有等待者，`a_waits/b_waits` 都是 0，不能证明 PI 或立即天花板在真实竞争下仍成立。P13.11 增加 `RT_LOCK_CONTEND`（默认 0）夹具：`locklow`（RT 3）先持 A、再持 B，每轮在持两层时做 20µs 临界区；`lockmed`（RT 1）在主控首次等锁窗口内空转；主控 `rt_control`（RT 0）每轮在 low 持 A 时抢 A。low 先放行主控尝试并阻塞，再完成临界区释放，保证每轮产生一次真实等待。

- 三种模式：M0 `PI=0, ceiling=-1` 反转对照；M1 `PI=1`；M2 `PI=0, ceiling=0` 立即天花板。各独立 clean build、各跑 3 次。
- 九次全部 `rc=0 err=0 lo=1000 hi=1000 third=-1 lifo=-1 depth=0 low_depth=0 high_depth=0 a_locks=2000 b_locks=2000 a_waits=1000 b_waits=0 low_p=3`。
- M0：`wait_us=31,340/31,235/33,296`，`med_ticks=3`，`a_boost/a_restore=0/0`；反转对照有效。
- M1：`wait_us=1,188/1,248/1,229`，`med_ticks=0`，`a_boost/a_restore=1000/1000`。
- M2：`wait_us=986/1,016/986`，`med_ticks=0`，`a_boost/a_restore=1000/1000`。
- 次级 RT 九次全部 `miss=0 qerr=0 exec_wall_over=0`，最大 `exec_max_us=1947`，距 2ms 预算余 53µs。
- 边界：只覆盖外层 A 的真实竞争，B 作为第二层全程被持有但无独立等待者（`b_waits=0`）；没有新增第 3 层锁，也没有修改 `TASK_RT_MUTEX_HOLD_MAX`。内层锁的链式提升仍是 P13.7 的单次夹具。
- 默认 clean build 不变：`kernel.bin=99,400B`、`text=99,124`、`data=232`、`bss=18,300`；12 秒 smoke 无 panic。

证据：`tests/kernel/results/2026-11-28/p1311-lock-contention.md`、`p1311-lock.sh`、`p1311-m0/1/2-r1..r3.log`、`p1311-m0/1/2-kernel.bin`、`p1311-default-smoke.log`。

## P13.12 RT 锁等待队列按有效优先级选序

P13.11 每把 A 只有一个等待者，`a_waits=1000` 是 1000 次串行等待，不能证明多个不同优先级等待者同时排队时的选序。P13.12 给 `wait_queue` 增加优先级模式，`rt_mutex` 的 `waiters` 默认启用；pipe/console 仍保持 ticket FIFO。

### 实现

- `struct wait_queue` 增加 `u8 priority` 和 3 字节显式填充；`wait_queue_init()` 默认 `priority=0`，新增 `wait_queue_set_priority(q, 0|1)`。
- `wait_queue_wake_one()`：`priority=0` 仍只比较 `wait_ticket`，保持 P11.6 的 FIFO；`priority=1` 先比较 `task_struct.priority`（有效优先级，数值小者高），同优先级再比较 `wait_ticket`。
- `wait_queue_depth()` 从 static 改为公开，夹具用它确认三个等待者真的同时处于 `BLOCKED`，避免串行等锁被误判成并发排队。
- `rt_mutex_init()` 在初始化 `waiters` 后调用 `wait_queue_set_priority(...,1)`；P13.5/P13.6/P13.7 的 PI、天花板、两层链和 LIFO 解锁语义未改。
- 没有改 `TASK_RT_MUTEX_HOLD_MAX`，没有加第 3 层锁，也没有改通用 wait_queue 的 FIFO 默认值。

### 夹具

`app/rtbench/rtbench.c` 新增 `RT_LOCK_PRIO`（默认 0）和 `RT_LOCK_PRIO_ORDER`（默认 1）：

- `priohold`（RT 3）先拿锁并阻塞；
- `priow2`、`priow1`、`priow0` 按 RT2→RT1→RT0 的逆优先级顺序入队，每步等到 `wait_queue_depth()==n` 再放行下一个；
- 三个等待者全部 BLOCKED 后释放 holder；FIFO 应唤醒 ticket 最小的 RT2，优先级模式应唤醒有效优先级最高的 RT0；
- 输出 `LOCK_PRIO mode= order= depth= end_depth= locks= waits= boost= restore= err= done= holder_p=`。

构建：`-DAEVUM_RT_BENCH -DRT_LOCK_PRIO=1 -DRT_LOCK_PRIO_ORDER=0|1 -DRT_LOCK_CONTEND=0 -DRT_PI_TEST=0 -DRT_PI_CHAIN=0 -DRT_BG_TASKS=0`，两种模式各独立 clean build、各跑 3 次。

### 结果

| mode | order（RT0/RT1/RT2 的获得顺序） | depth | locks/waits | boost/restore | err |
|---|---|---|---|---|---|
| FIFO `ORDER=0` | `3,2,1`（RT2→RT1→RT0） | 3 | 4/3 | 3/1 | 0 |
| 优先级 `ORDER=1` | `1,2,3`（RT0→RT1→RT2） | 3 | 4/3 | 3/1 | 0 |

- 两种模式三次逐字一致；`depth=3` 证明三个等待者同时排队，`end_depth=0` 证明全部离开队列，`done=3` 证明三个都完成。
- `boost=3` 是 RT2、RT1、RT0 依次把 owner 从 RT3 提升到 0 的累计次数；`restore=1` 是 holder 最外层解锁后恢复 RT3，`holder_p=3` 与之一致。
- FIFO 对照的 `3,2,1` 与优先级模式的 `1,2,3` 直接证明“解锁不再按 ticket 选人”，而不是只验证了锁能释放。

### P13.11 回归

- 九次全部保持 `rc=0 err=0 lo=1000 hi=1000 third=-1 lifo=-1 depth=0 low_depth=0 high_depth=0 a_locks=2000 b_locks=2000 a_waits=1000 b_waits=0 low_p=3`。
- M0 `wait_us=30,906/34,590/32,751`、`med_ticks=3`；M1 `1,068/809/1,071`、`med_ticks=0`；M2 `1,013/692/1,027`、`med_ticks=0`。
- 九次 `miss=0 qerr=0 exec_wall_over=0`，最大 `exec_max_us=1941`，仍在 2ms 预算内。
- P13.11 每把 A 只有一个等待者，所以本次改动不改变其选序结果；回归用于确认 `wait_queue` 结构、`rt_mutex_init` 和 boost/restore 没有被破坏。

### 构建与体积

- 默认 clean build：`kernel.bin=99,432B`（P13.11 99,400B，+32B）、`text=99,166`、`data=232`、`bss=18,332`；`__bss_start=0x98480`、`__bss_end=0x9CC1C`，距 `AEVUM_KERNEL_END=0x9D000` 余 `0x3E4`（996B）。
- 194+1 扇区，镜像上限 118,784B，余 19,352B；`disk.img=1,474,560B`。
- 默认镜像 12 秒 smoke，QEMU 返回 0，串口未见 panic 文本；`kernel.bin`/`disk.img` 已恢复为默认构建。

### 边界

- 只覆盖“3 个不同优先级等待者 + 单把锁”；同优先级 tie 已按 ticket 实现，但本轮没有单独构造同优先级等待者矩阵。
- 没有覆盖多把锁链上的多等待者、内层 B 的独立等待者、第 3 层锁、EINTR 退出等待后重新计算 owner boost、SMP/per-CPU 或用户态 mutex ABI。
- `wait_queue` 仍是 16 槽线性扫描，`wake_one` 是 O(16)，不是真正的有序链表；本轮只改选序，不改复杂度。
- `wait_us` 没有作为验收指标；本夹具的结论以 `order/depth/waits/boost/restore/err` 为准。

证据：`tests/kernel/results/2026-11-28/p1312-priority-wait.md`、`p1312-prio.sh`、`p1312-fifo-r1..r3.log`、`p1312-prio-r1..r3.log`、`p1312-fifo-kernel.bin`、`p1312-prio-kernel.bin`、`p1312-default-smoke.log`。

## P13.13 内层 B 的真实竞争与 1000 轮链式提升

P13.11 的 B 只被 low 持有，`b_waits=0`，没有独立等待者；P13.7 的链式提升只有单次夹具。P13.13 在同一把 A、B 上加入 RT1 的 med 持有者，让 RT3 的 low 每轮真实阻塞在 B 上，共 1000 轮；主控 RT0 每轮等 A，形成 `high -> low(A) -> med(B)`。

### 夹具

`app/rtbench/rtbench.c` 新增 `RT_CHAIN_STRESS`（默认 0）、`RT_CHAIN_STRESS_CHAIN`（默认 1）、`RT_CHAIN_STRESS_ROUNDS`（默认 1000），并接入 `rt_control()`。

- `pstressmed`（RT1）：拿 B，等 `med_release_seq`；释放 B 后等 `med_next_seq` 再拿下一轮 B。
- `pstresslow`（RT3）：拿 A，等 B；拿到 B 后做 20µs 临界区，释放 B、A；每轮经 `low_next_seq` 重新拿 A。
- 主控（RT0）：每轮等 A；链只在这时形成。
- `pstressobs`（RT3）：主控设置 `observe_req=i` 后阻塞；low 先运行并阻塞 B，observer 随后读 `wait_queue_depth(&B.waiters)==1`，置 `observe_seen=i` 并唤醒主控。主控在 RT0 调 `task_yield()` 不会切到 RT3，所以必须用真正阻塞加观测任务，不能靠主控轮询。
- 输出 `CHAIN_STRESS chain= rounds= done= err= high_err= low_err= med_err= obs_err= a_locks= b_locks= a_waits= b_waits= a_boost= b_boost= a_restore= b_restore= low_p= med_p= low_after= med_after= high_p= b_depth= low_rounds= wait_us=`。

调试中布尔握手失败：10 轮 `b_locks=848,852`、1000 轮 `b_locks=115,616,417`，med 在 `release`/`next` 同时为 1 时反复拿/放 B。改成单调序号 `med_release_seq`/`med_next_seq`/`med_free_seq`/`low_go_seq`/`low_next_seq` 后，10 轮 `b_locks=20`、1000 轮 `b_locks=2000`。

### 正式结果

2 模式 × 3 次，每次 1000 轮，六次共同：

```text
done=1 err=0 high_err=0 low_err=0 med_err=0 obs_err=0
a_locks=2000 b_locks=2000 a_waits=1000 b_waits=1000
a_restore=1000 b_restore=1000
low_p=0 low_after=3 med_after=1 high_p=0 b_depth=1 low_rounds=1000
```

| mode | a_boost | b_boost | med_p | wait_us（R1/R2/R3） |
|---|---:|---:|---:|---|
| `chain=0` | 1000 | 1000 | 1 | 28,575 / 28,332 / 27,799 |
| `chain=1` | 2000 | 1000 | 0 | 27,854 / 28,444 / 29,332 |

- `chain=0` 的 A 等待只提升直接 owner low，med 保持 RT1；`chain=1` 通过 `high -> low(A) -> med(B)` 把 med 提升到 RT0。
- `b_waits=1000`、`b_depth=1` 证明 low 每轮真的阻塞在 B 上；`b_locks=2000` 证明 med 与 low 各拿 B 1000 次；`a_locks=2000` 是主控与 low 各拿 A 1000 次。
- `b_boost=1000` 两种模式都有；`a_boost=1000/2000` 是链是否多提升一层 med 的直接差异。
- 六次 `a_restore=b_restore=1000`、`low_after=3`、`med_after=1`、`high_p=0`，无优先级泄漏。
- `wait_us` 是 TCG 墙钟累计，不作为验收门槛。

### 回归

- P13.11 九次保持 `rc=0 err=0 lo=1000 hi=1000 third=-1 lifo=-1 depth=0 low_depth=0 high_depth=0 a_locks=2000 b_locks=2000 a_waits=1000 b_waits=0 low_p=3`；M0 `30,830/33,094/31,005`、`med_ticks=3`，M1 `1,182/1,133/1,182`、`med_ticks=0`，M2 `964/1,076/658`、`med_ticks=0`；最大 `exec_max_us=1,952`，`miss=0 qerr=0 exec_wall_over=0`。
- P13.12 六次保持：FIFO `3,2,1`，优先级 `1,2,3`；两边 `depth=3 end_depth=0 locks/waits=4/3 boost/restore=3/1 err=0 done=3`。

### 构建与体积

- 默认 clean build：`kernel.bin=99,432B`，与 P13.12 相同；`text=99,166`、`data=232`、`bss=18,332`。
- `__bss_start=0x98480`、`__bss_end=0x9CC1C`，距 `AEVUM_KERNEL_END=0x9D000` 余 `0x3E4`（996B）；195/232 扇区，镜像上限 118,784B，余 19,352B。
- 默认镜像 SHA256 与 P13.12 相同；12 秒 smoke 在 timeout 处保持运行（124），6 秒 `screendump` 主页面正常，无 panic。
- `out_i32` 定义改为只在 `RT_LOCK_STRESS || RT_LOCK_CONTEND` 时编译，默认构建不再报 unused-function；重建 c0/c1 测试镜像与正式矩阵镜像逐字节一致。

### 边界

- 只覆盖“3 个不同优先级任务 + 单把外层 A + 单把内层 B”；没有第 3 层锁，`TASK_RT_MUTEX_HOLD_MAX` 仍为 2。
- 不覆盖同优先级多等待者 tie、EINTR 退出等待后重算 owner boost、SMP/per-CPU、用户态 mutex ABI；`wait_queue` 仍是 16 槽 O(16) 线性扫描。

证据：`tests/kernel/results/2026-11-28/p1313-chain-stress.md`、`p1313-chain.sh`、`p1313-c0-r1..r3.log`、`p1313-c1-r1..r3.log`、`p1313-c0-kernel.bin`、`p1313-c1-kernel.bin`、`p1313-default-smoke.log`、`p1313-default.png`。

## P13.14 三层 RT 锁与三层链 1000 轮

P13.14a 先做三条件预检：BSS 预算、链传播观测字段、三层矩阵验收口径。临时副本把常量改成 3 后测得 `kernel.bin=99,496B`、`bss=18,396`、`__bss_end=0x9CC9C`，距设计余量门槛 `0x9CD00` 还有 100B，判定 Go；残余风险是链遍历合法性检查和最终体积必须复测。P13.14b 在用户批准后实现。

### 实现

- `TASK_RT_MUTEX_HOLD_MAX 2 -> 3`；`task_rt_mutex_boost_chain()` 的递归上限改为该常量，最多提升 3 个 owner。
- 新增 `task_rt_mutex_holds()`，每跳确认下一 owner 仍持有当前内层锁；`inner->owner` 为空、等于当前任务或 origin 时停，origin 截断环和重复 owner。
- `rt_mutex_unlock()` 仍用 `task_rt_mutex_unhold()` 做 LIFO 检查，仍只在 `held_mutex_depth==0` 时恢复 base_priority；三层解锁复用原结构。
- `rtbench.c` 新增 `RT_CHAIN3`、`RT_CHAIN3_CHAIN`、`RT_CHAIN3_ROUNDS`、`RT_HOLD3`，接入 `rt_control()`；`RT_BOOT` 改为 `P13.14`。
- P13.11/P13.8 的边界夹具同步从“第 3 把锁 -1”改为“第 3 把锁 0、第 4 把锁 -1”；A/B 两层竞争循环不变。

### 三层链夹具

`p3c`（RT3）先持 C 等 `c_release_seq`；`p3med`（RT2）持 B 后阻塞 C；`p3low`（RT3）持 A 后阻塞 B；主控（RT0）等 A；`p3obs`（RT3）先 warm 确认 med 已阻塞 C，每轮先确认 B 深度 1 并放行主控等 A，再确认 A 深度 1，读三个深度和三个 owner 优先级，最后放行 c。所有门控用单调序号。

初始化必须 `create c -> wait c_ready -> create med -> wait b_ready -> create low -> wait a_ready -> create obs -> warm`。如果先全部创建再统一等待，med 会在 c 拿到 C 前完成一轮，正式矩阵会少一次 A/B/C 等待。`chain=1` 还要求 low 先阻塞 B、主控再等 A，否则 A 链只提升 low，`a_boost` 停在 2000。

### 正式结果

2 模式 × 3 次 × 1000 轮，六次共同：

```text
done=1 err=0 high_err=0 low_err=0 med_err=0 c_err=0 obs_err=0
a_locks=2000 b_locks=2000 c_locks=2000
a_waits=1000 b_waits=1000 c_waits=1000
a_restore=1000 b_restore=1000 c_restore=1000
low_p=0 a_depth=1 b_depth=1 c_depth=1
low_after=3 med_after=2 c_after=3 high_p=0
low_rounds=1000 med_rounds=1000 c_rounds=1000
```

| mode | a_boost | b_boost | c_boost | med_p | c_p | wait_us（R1/R2/R3） |
|---|---:|---:|---:|---:|---:|---|
| `chain=0` | 1000 | 1000 | 1000 | 2 | 2 | 82,172 / 78,347 / 77,360 |
| `chain=1` | 3000 | 2000 | 1000 | 0 | 0 | 76,078 / 77,104 / 75,984 |

`chain=1` 的 `a_boost=3000` 是 `high -> low(A) -> med(B) -> c(C)` 走满三层；`b_boost=2000` 是 low 等 B 时再走 `med -> c` 一层；`c_boost=1000` 两边相同，因为 med 等 C 时直接提升 c，c 的 `pi_blocked_on=0` 截断。

### HOLD3 边界

独立 build（`RT_HOLD3=1`）3 次一致：

```text
HOLD3 locks=3 depth=3 fourth=-1 bad_unlock=-1 after=0 err=0
```

单任务拿 A/B/C 后 `depth=3`；第 4 把 D 返回 -1；持 A/B/C 时解锁 A 返回 -1；按 C/B/A 释放后 `depth=0`。

### 回归

- P13.13 六次保持 `err=0`、`a_locks=2000 b_locks=2000 a_waits=1000 b_waits=1000 a_boost=1000/2000 b_boost=1000 low_p=0 med_p=1/0 b_depth=1 low_rounds=1000`；`chain=0` wait_us `27,659/27,789/27,176`，`chain=1` `27,367/27,955/28,674`。
- P13.12 六次保持 FIFO `3,2,1`、优先级 `1,2,3`，两边 `depth=3 end_depth=0 locks/waits=4/3 boost/restore=3/1 err=0 done=3 holder_p=3`。
- P13.11 九次保持 `rc=0 err=0 lo=1000 hi=1000 depth=0 low_depth=0 high_depth=0 a_locks=2000 b_locks=2000 a_waits=1000 b_waits=0 low_p=3`；边界变为 `third=0 fourth=-1 lifo=-1`。M0 `32,542/33,210/31,394 med_ticks=3`，M1 `1,165/1,267/1,087 med_ticks=0`，M2 `1,219/1,981/1,333 med_ticks=0`；最大 `exec_max_us=2,014`，M2 R3 有 1 次 `exec_wall_over=1`，其余 `miss=0 qerr=0`。
- P13.8 `LOCK_STRESS loops=1000 err=0 third=0 fourth=-1 lifo=-1 depth=0 a_locks=1000 b_locks=1000 a_waits=0 b_waits=0`。

P13.11 的 `third` 从 -1 变成 0，是三层锁扩大的直接结果；A/B 两层竞争、PI、立即天花板数值仍保持。

### 构建与体积

- 默认 clean build：`kernel.bin=99,496B`（P13.13 +64B）；`text=99,233`、`data=232`、`bss=18,396`。
- `__bss_start=0x984C0`、`__bss_end=0x9CC9C`，距 `AEVUM_KERNEL_END=0x9D000` 余 `0x364`（868B）；`__bss_end<=0x9CD00` 的设计余量满足。
- 195/232 扇区，镜像上限 118,784B，余 19,288B；`disk.img=1,474,560B`。
- SHA256：kernel `1007116252d68a947f6ca797fb9e1916e4345bba4d36c52c12c77273611a2ccf`，disk `a8effaff01383b9175e671752b9b9ef2c73f76475976da7f4d3087c9e10c5d21`。
- 12 秒默认 smoke 保持运行；6 秒 `screendump` 主页面正常。c0/c1/h3 测试镜像重建后逐字节一致。

### 边界

- 最多 3 个 owner；第 4 个不追。环检测只有 origin 截断和“仍持有内层锁”校验，不是通用死锁检测。
- 只覆盖单核、内核态 RT 锁；不覆盖 SMP/per-CPU、用户态 mutex ABI、EINTR 退出等待后的 boost 重算、同优先级多等待者 tie。
- `wait_queue` 仍是 16 槽 O(16) 线性扫描。BSS 只剩 868B，后续不能默认继续扩静态数组。

证据：`tests/kernel/results/2026-11-29/p1314-three-layer-lock.md`、`p1314-chain3.sh`、`p1314-c0-r1..r3.log`、`p1314-c1-r1..r3.log`、`p1314-h3-r1..r3.log`、`p1314-regress-p1313.out`、`p1314-regress-p1312.out`、`p1314-regress-p1311.out`、`p1314-default.png`。
