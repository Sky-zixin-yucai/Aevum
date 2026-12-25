# 内核施工说明（归属唯一 / 失败可见）

本目录是 32 位裸机多进程教学内核。`kernel.c` 已拆成模块目录，构建入口仍是
`make clean && make all`，产物仍是 `disk.img` 给桌面「内核实况」读取；同一个
`kernel.bin` 也用作启动台（`D` 页磁盘识别 + `Enter` 交棒），两套用途共用一次构建。

## 一、模块与归属

每个可变字段只有一个写者。其他模块只能通过该模块导出的接口读快照或提交请求。

| 模块 | 文件 | 唯一归属 | 对外接口 |
| --- | --- | --- | --- |
| 内存布局 | `config/memory.h` | 物理地址常量 | 只读宏 |
| 基础类型 | `include/kernel/types.h` | `i32/u32/u16/u8/i64/u64` | 只读类型 |
| 错误入口 | `kernel/error/error.c` | 错误屏、停机 | `aevum_fail()` |
| 任务 | `kernel/task/task.c` | `task_struct` 字段、`tasks[]`、`current_task`、`pid_map`、切换轨迹、`cpu_ticks`/`vruntime`/`fpu_state`；P7.1 增加 `tgid/exit_code` 与线程创建/回收/终止/快照 helper；P7.2 增加 `detached` 标志与调度器延后回收；P7.3 验证主线程 ZOMBIE 后 worker 仍可 join 并继续调度；P7.4 增加 `task_yield_wait()`，只在 wait/join 轮询记 vruntime，普通 yield 不记；P7.5 增加 `task_block_until()` 与 `task_wake_process()`，并在任务真正 ZOMBIE 后触发 `process_notify_task_zombie()`；P8 增加 `kthread/kthread_wait_tid/kernel_entry/kernel_arg` 字段、`task_create_kernel_arg()`、`task_wake_kthread_waiters()`、`task_reap_kthread()`，并让 `task_reap()` 跳过动态 kthread；P9 增加 `zombie_ticks`、`task_reap_unjoined_kthread()`，并在调度器里挂 `kthread_reap_unjoined()`；P11.1 增加 `wake_tick`、`task_block_until_timeout()`、`task_sleep_ticks()`、`task_timer_stats()` 和 IRQ0 的 `task_wake_expired()`；P11.2 增加 `task_priority_get()` / `task_priority_set()`，并让 fork/clone 从当前任务继承优先级；P11.3 增加 `struct wait_queue`、`task_struct.waitq`、`task_block_on()`、`wait_queue_wake_all()`、`task_io_stats()`；P11.4 增加 `idle_task` 选择规则、`task_set_idle_task()`、`task_note_idle_hlt()`、`task_idle_hlt_total()`，让 `task_pick_next()` 只在没有非 idle READY 时返回 idle；P11.5 增加 `slice_left`、`TASK_SLICE_TICKS`、`task_slice_stats()`，IRQ0 片未尽直接返回当前帧，片到期才重选；P11.6 增加 `wait_ticket`、`wait_queue_wake_one()`、`task_wq_stats()`，把已阻塞等待者按票据 FIFO 定向唤醒；P11.7 增加 `eintr_total` / `task_eintr_total()`，在 `task_block_until/task_block_until_timeout/task_block_on` 内检查 pending signal 并以内部码 2 返回 | `task_boot/task_create/task_create_kernel_arg/task_create_thread_user/task_start/task_current/task_exit/task_yield/task_yield_wait/task_block/task_wake/task_pid_used/task_pid_of/task_snapshot_pid/task_preempt_total/task_cpu_total/task_process_live_threads/task_detach_thread/task_reap_thread/task_release_process_threads/task_priority_get/task_priority_set/task_set_idle_task/task_note_idle_hlt/task_idle_hlt_total/task_slice_stats/task_eintr_total` |
| 动态 kthread | `kernel/task/kthread/kthread.c` | P8 唯一 owner：`kthread_create` 从 `kernel_stack_alloc()` 取 4KB 动态栈，经 `task_create_kernel_arg()` 建 ring0 任务；`kthread_exit` 置退出码并转 ZOMBIE；`kthread_join` 用 `task_block_until()` 等待目标 ZOMBIE，再回收栈/PID/任务槽；P9 增加 100 tick grace 的 `kthread_reap_unjoined()`，`kthread_stats()` 导出 created/exited/reaped/auto_reaped/failed/join_blocks/join_wakes/live。kthread 没有 PCB，也不进入用户线程组 | `kthread_boot/kthread_create/kthread_exit/kthread_join/kthread_self/kthread_stats/kthread_reap_unjoined` |
| 进程家族 | `kernel/task/family/family.c` | `family[]`、`reaper`、最近一次重挂事件；只写 `ppid` 关系 | `family_boot/set_reaper/add/exit/snapshot/last_event` |
| 用户 PCB | `kernel/proc/process.c` | PCB 槽、PID/PPID、LIVE/ZOMBIE（P10 后回收直接清零，不再产生 DEAD 墓碑）、wait status、fork/exec/reap；P6.0 的 `wait` 先校验直接子进程，并记录最近一次 orphan/reparent 事件；P7.1 以 `process` 为 TGID 资源组，增加 `clone/thread_exit/thread_join/gettid` 和线程组回收；P7.2 增加 `thread_detach`；P7.3 主线程先退只结束当前任务，并移除已无读者的 `process->task` 指针，避免主线程被 join 后悬空；P7.4 `process_snapshot()` 在有任务时改用 `task_info.stack_top`，并让 wait/join 轮询走 `task_yield_wait()`；P7.5 `process_wait` / `thread_join` 改走 `task_block_until()`，新增 `process_notify_task_zombie()` 与 wait/join 阻塞/唤醒计数；P11.1 抽出 `process_wait_common()`，新增 `process_wait_timeout()` 走 `task_block_until_timeout()`，返回子 PID/0 超时/-1；P11.2 让 `process_clone_thread_current()` 去掉被忽略的 priority 参数、改用调用线程优先级；P11.7 增加 `process_signal_take_current()`，`process_wait_common()` / `process_thread_join_current()` 在阻塞返回 2 时返回 -3 | `process_snapshot/process_slot_space/process_slot_fd_info/process_last_orphan/process_clone_thread_current/process_thread_exit_current/process_thread_join_current/process_thread_detach_current/process_exit_snapshot/process_wait_timeout/process_signal_take_current` |
| 地址空间 | `kernel/mm/address_space/address_space.c` | 用户 PD/PT、用户页、CR3 切换与地址空间槽 | `address_space_boot/kernel/create_user/switch/release/cr3/id/set_mode/...` |
| 页错误 | `arch/x86/cpu/fault/page_fault.c` | IDT 14 门、CR2/ERR/EIP 记录、用户 #PF 修复/终止、内核态 panic 页、受控探针 | `page_fault_init/last/count/clear/probe` |
| 同步异常 | `arch/x86/cpu/exception/exception.c` | IDT 0/3/6/13 门、用户 `#DE/#BP/#UD/#GP` 现场、信号映射、默认终止、CPL0 诊断停机 | `exception_init/clear/last/count/vector_count/..._name` |
| TSS | `arch/x86/cpu/tss/tss.c` | `tss.esp0/ss0`、TSS 描述符、`ltr` | `tss_init/tss_set_esp0` |
| 系统调用 | `arch/x86/cpu/syscall/syscall.c` | `int 0x80` 入口、调用计数、最后 CS；分发 `eax=2..29`，新增 `18 spawn`、`19 clone`、`20 thread_exit`、`21 gettid`、`22 thread_join`、`23 thread_detach`、`24 sleep`、`25 wait_timeout`、`26 getpriority`、`27 setpriority`、`28 read_block`、`29 write_block` | `syscall_init/dispatch/count_total/last_cs` |
| 用户程序 | `user/ring3/ring3.asm` | 被复制进每个用户地址空间的 ring3 代码；同一段代码按 `mode` 进入正常/故障路径；P4.3 增加第四轮 pipe/fork/exec/read/wait；P4.4 增加 mode 4 console 父子共享 fd 0/1；P7.1 在 D lane 增加 `clone` worker、共享计数器、`thread_exit` 与 `thread_join`；P7.2 增加自 detach 的第二个 worker 与 `DETD` 验收；P7.3 增加 join/detach 非法参数矩阵和“主线程先退、worker 继续”子进程；P7.4 增加“主线程不 join、两个 worker 继续、最后线程触发整组回收”子进程；P7.5 增加“父 wait 阻塞、子主线程 join 阻塞、worker 退出后双层唤醒”子进程；P11.1 增加 D lane timer 轮：慢子 `sleep(20)`/exit(7)、快子 `sleep(1)`/exit(9)，父用 `wait_timeout(5)` 超时再用 50/20 tick 回收，写 `0x401250="TMR1"`；P11.2 在同一轮加入 `getpriority/setpriority`、fork 继承和 clone 继承断言，写 `0x401260="PRI1"`；P11.3 增加 `spawn(image_id=3)` 的阻塞 I/O lane，写 `0x4012A0="IOB1"` 并显示 `io OK` | `user_program_start/end` |
| 用户 exec 镜像 | `user/exec/exec.asm` | P4.2 的第二个 flat 镜像，固定链接在 `0x400000`；从新栈校验 `argv/envp`，写 PID/`EXEC`/`ARGV`/`ENVP` 后 `exit(10)`，失败码 20..25 | `user_exec_start/end` |
| 用户 pipe 镜像 | `user/exec-pipe/exec_pipe.asm` | P4.3 image 2，固定链接在 `0x400000`；从 `argv` 取 fd，向继承的写端写 4 字节 `PIPE` 后 `exit(12)`，失败码 26..31 | `user_pipe_exec_start/end` |
| 用户阻塞 I/O 镜像 | `user/exec-io/exec_io.asm` | P11.3 image 3，固定链接在 `0x400000`；验证空 pipe 超时、fork 后阻塞读 `IORD`、填满 pipe 后阻塞写 1B；仅用 data 页做 payload，成功写 `IO13`/`P11.3 IO OK\n` 后 exit(0) | `user_io_exec_start/end` |
| 每进程 fd 表 | `kernel/proc/fd/fd.c` | 8 槽 fd 表、fork 复制、close_all、pipe/read/write/close 与用户指针校验；fd 0/1 是 console 读/写，kind 区分 console 与 pipe；P5.2 增加逐 fd `used/kind` 快照 | `proc_fd_table_*/proc_fd_pipe/read/write/close/console_open/proc_fd_snapshot`；P11.3 增加 `proc_fd_read_block/write_block` |
| 匿名 pipe | `kernel/ipc/pipe/pipe.c` | 4 个对象、64 字节环形缓冲、`refs/readers/writers`、最后引用释放后回池；P11.3 增加 `read_wq/write_wq` 与 `pipe_read_block/pipe_write_block` | `pipe_create/acquire/release/read/write/live_count` |
| console 设备 | `drivers/console/console.c` | 16 字节 US ASCII 输入队列、8×64 输出行缓存、COM1 镜像、scan/push/drop 统计；P11.3 增加 `input_wq` 与 `console_read_block` | `console_input_push/read/write/reset/...` |
| console 演示 | `app/console/demo/demo.c` | mode 4 用户进程；父 fork 后关闭自身 0/1，子进程继续读 fd0/写 fd1 | `console_demo_start/stop/alive/...` |
| console 渲染 | `app/console/render/render.c` | 独立 X 全屏页，显示 close 边界、输入队列、输出行和 UART 字节 | `console_render_frame` |
| 用户演示 | `app/user/demo/demo.c` | A/B/C/D/F 的创建、停止、地址空间和 PID；D 的子进程由 fork 产生；D lane 在 wait 前 yield 262144 次，留出可观察 ZOMBIE 窗口；P7.1 增加 `clone` 后的共享计数器、join 返回值和 `THRD` 验收字；P7.2 增加自 detach worker 的 `DETD` 验收；P7.3 增加 `EDGE` 与 `MTHR` 验收；P7.4 增加 `GRP4` 与 `MGRP` 验收；P7.5 增加 `BLK5` / `WBLK` 验收与 `user_demo_block_ok()` | `user_demo_start/stop/alive/error/pid/space/thread_tid/thread_join_ret/thread_shared/thread_ok/thread_det_*/thread_edge_ok/main_first_ok/thread_group_ok` |
| V 页导航 | `app/user/page/page.c` | 页面模式、选中 PCB 槽、10 行窗口；扫描码解释的唯一 owner | `user_page_reset/key/mode/selected_slot/first_slot/name` |
| V 页渲染 | `app/user/render/render.c` + `draw.c` | 公共标题/页签/slot 状态/底栏/页面分派；`draw.c` 统一十进制/十六进制、进程/VMA/fd 状态名与颜色 | `user_render_frame` |
| V 页子页 | `app/user/render/slots.c` / `tree.c` / `address.c` / `fd.c` | 每页只读 PCB/AS/fd/信号快照并画自己的行布局；P6.0 的 TREE 页只读 `process_last_orphan()`；P7.1 的 ADDRESS/SLOTS 页显示 `THR/TID` 与 `THREAD tid/join/shared/THRD`；P7.2 的 ADDRESS 页增加 `det OK`，用于验证 detached worker 自 detach 与 join 拒绝；P7.3 增加 `main OK` 与 `arg OK`；P7.4 增加第 20 行 `grp OK`；P7.5 增加第 15 行 `blk wait_blocks/join_blocks` 与第 21 行 `blk OK` | `ur_render_*` |
| 端口 I/O | `include/arch/x86/io.h` | `in/out` 指令封装 | `port_inb/port_outb`（内联） |
| 中断/定时 | `arch/x86/cpu/interrupt/interrupt.c` | IDT、8259A PIC、PIT 100Hz、IRQ0 EOI | `interrupt_init/interrupt_set_user_gate/interrupt_eoi` |
| VGA | `drivers/video/vga/text/vga.c` | 影子显存 `0x20000`、`0xB8000` 刷新 | `vga_*` |
| 串口 | `drivers/serial/uart/uart.c` | COM1、`0x30000` 快照、差量帧缓冲 | `uart_*` |
| 键盘 | `drivers/input/keyboard/keyboard.c` | 无状态；只读扫描码 | `keyboard_poll()` |
| PCI 配置空间 | `kernel/pci/pci.c` + `include/arch/x86/pci.h` | 机制 #1 的 `0xCF8/0xCFC` 访问、`pci_find(vendor,device,subsys)`、`pci_io_bar(slot)`；不缓存设备表，每次现查 | `pci_find/pci_io_bar` |
| IDE 只读盘 | `kernel/disk/ata.c` | `struct disk_info disks[DISK_MAX]`、`ndisk`、`cur_src`；PIO 读扇区、LBA28/LBA48、MBR/GPT/EBR 链、`fs_of_part()`；`blk_read()` 按 `src` 分派 ATA/virtio，是"读哪个盘"的唯一入口 | `disk_probe_all/disk_get/disk_count/blk_read/fs_of_part` |
| virtio-blk | `kernel/disk/virtio_blk.c` + `include/kernel/virtio_blk.h` | 设备发现、`queue_pfn`、动态队列（legacy 的 `QueueNum` 只读）、`sea_pfn`；交棒前 `virtio_blk_handback()` 把队列还给 SeaBIOS，之后 `ready=0` 拒绝再读 | `virtio_blk_init/read/write/capacity/ready/io/handback` |
| 交棒 | `kernel/disk/boot.c` | 盘号鉴权、MBR 副本（`0x6000`）、`PROBE_FLAG(0x610)`、跳板搬运、`virtio_blk_handback()` 调用点；成功不返回 | `disk_boot` |
| 交棒跳板 | `arch/x86/cpu/boot/chain16.asm` | 16 位实模式：IDTR/GDTR/PIC/PIT 恢复、按 MBR 内容认 BIOS 盘号、`int13` 读扇区、`retf` 进 BIOS；代码区必须 < `0x200`，GDT 固定落 `0x0A00` | `chain16_bin`（嵌入内核） |
| 启动台页面 | `app/panel/panel.c` + `include/app/panel/panel.h` | `sel`、`boot_msg`、页面行号与键位解释；只读 `disk_info` 快照；`Enter` 调 `disk_boot()` 并把失败码翻成英文行 | `panel_enter/panel_frame/panel_key` |
| 定点 | `lib/fixed/fixed.c` + `include/lib/fixed.h` | Q16.16 运算 | `fx_mul/fx_div/isqrt64/fx_sqrt` |
| 三角 | `lib/math/trig.c` | `sin_tab`、`fx_sin_deg` | `fx_sin/fx_cos/fx_deg/fx_rad` |
| 格式化 | `lib/format/format.c` | 十进制/十六进制/定点转字符串 | `fmt_dec/fmt_hex/fmt_hex_width/fmt_fx` |
| 运动学 | `app/arm/kinematics/kinematics.c` | 纯函数，无状态 | `arm_fk/arm_jacobian/arm_solve` |
| 控制 | `app/arm/control/control.c` | `q/dq/points/target/...` 与 `arm_status` 快照 | `arm_control_init/step/toggle_nullspace/status` |
| 渲染 | `app/arm/render/render.c` | 轨迹环形缓冲 `trace[]`；只读 `arm_status` | `arm_render_init/frame/trace_push` |
| 应用装配 | `app/arm/app/app.c` | `p_control/p_render/p_idle`；创建三个常驻任务，idle 创建后登记 `task_set_idle_task()`；键盘分发（含 `V` / `K`）；P11.4 增加 I 键 idle 探针：control/render 在循环顶部按 `idle_probe_phase` 入 BLOCKED，idle 在 `sti; hlt` 中等到探针到期再唤醒两者 | `arm_app_init/start` |
| FPU 上下文实验 | `app/fpu/demo/demo.c` | `active/stop/done[]/lanes[]`；两个任务各自维护 XMM0 标签与计数 | `fpu_demo_start/stop/live/read` |
| FPU 实验渲染 | `app/fpu/render/render.c` | 全屏 VGA 布局；只读 `struct fpu_lane` 快照 | `fpu_render_frame` |
| 家族树演示 | `app/tree/demo/demo.c` | `famP/famA/famB` 的创建、停止、done 标志；父进程退出由 `task_exit()` 触发 | `tree_demo_start/stop/alive/error` |
| 家族树渲染 | `app/tree/render/render.c` | 全屏树形页；只读 `family_entry` 与 `task_info` 快照 | `tree_render_frame` |
| 组合根 | `kernel/main/main.c` | 只做初始化编排 | `kernel_main()` |

约束：

- `task_struct` 对 `task.c` 以外不透明；外部不能直接写 `state`。
- 渲染只读 `struct arm_status` 快照，不直接读控制器的私有变量。
- VGA 只通过 `vga.c` 写；串口只通过 `uart.c` 写。
- `kernel_main` 不持有业务状态，只按依赖顺序装配并处理装配失败。

## 二、结构化错误

错误身份是 `(owner, field)` 字符串对，不再分配 `0xRRFFTT` 数字码。

- `owner`：出错模块
- `field`：失败字段名，失败函数直接返回该字符串
- `type`：分类标签（`missing` / `conflict` / `dependency` / `external` / `state`）
- `detail`：具体原因
- `at`：调用点

失败函数成功返回 `0`，失败返回字段名字面量，例如：

| 返回值 | 场景 |
| --- | --- |
| `"out"` | 出参为空 |
| `"entry"` | 入口为空 |
| `"stack"` | 栈顶越界或未 16 字节对齐 |
| `"slot"` | 任务槽满 |
| `"pid_hint.range"` | PID 提示越界 |
| `"pid_hint.used"` | PID 提示已被占用 |
| `"pid_pool"` | PID 位图 1..31 已耗尽 |
| `"state"` | 状态非法或当前任务不是 RUNNING |
| `"schedule"` | 调度器无法选出下一个 READY 任务 |
| `"pid"` | 唤醒时找不到 BLOCKED 任务 |
| `"space/proc/pid"` | 用户任务创建参数不全 |
| `"frame/space/proc/pid"` | fork 参数不全 |
| `"process_create_user"` | 用户演示创建进程失败 |

`aevum_fail()` 是唯一停机入口，错误屏必须带五要素：`owner`、`field`、
`type`、`detail`、`at`。`aevum_fail` 只打印这些结构化字段，不再打印十六进制错误码。

## 三、进程状态

`task_struct.state` 只有 `task.c` 能写。当前已经跑通的边：

| 起始 | 触发 | 目标 | 实现 |
| --- | --- | --- | --- |
| `UNUSED` | 创建任务 | `READY` | `task_create()` 末尾发布 |
| `READY` | 调度器选中 | `RUNNING` | `task_schedule_irq()` |
| `RUNNING` | 主动让出 / PIT 时间片到期 | `READY` | `task_yield()` / IRQ0 的 `task_schedule_irq()` |
| `RUNNING` | 主动阻塞 | `BLOCKED` | `task_block()` |
| `BLOCKED` | 别的任务唤醒 | `READY` | `task_wake(pid)` |
| `RUNNING` | 任务退出 | `ZOMBIE` | `task_exit()` |
| `ZOMBIE` | 调度器下一次进入 | `UNUSED` | `task_reap()` 释放 PID |

`RUNNING` 的三种离开方式现在统一走 `task_set_current_state(state)`：
`TASK_READY` 等价 `task_yield()`，`TASK_BLOCKED` 等价 `task_block()`，`TASK_ZOMBIE` 等价
`task_exit()`。设置 `TASK_RUNNING` 是无副作用 no-op；非 `RUNNING` 的当前任务传其他状态返回
`"state"`。这样 `state` 仍只有 `task.c` 一个写者，不会出现应用直接改状态后不切调度的情况。

`task_pick_next()` 只选择 `READY`，因此 `BLOCKED` 和 `ZOMBIE` 不会被调度。
PIT 通道 0 以 100Hz 触发 IRQ0，`task_schedule_irq()` 在 IRQ0 和 `int 0x40` 两条入口上做同一套调度；
`px` 是 IRQ0 实际造成的抢占切换数，`sw` 是全部切换数（含主动 `task_yield`）。

### 3.1 优先级加权公平选择

- `priority` 取值 `0..3`，P11.9 起权重 `weight = 8 >> priority`，即 `8/4/2/1`；priority 0 最高。
- 每个 PIT tick 给正在运行的任务 `vruntime += 64 / weight`。
- `task_pick_next()` 在 READY 任务中选择 `vruntime` 最小者；同值从 `prev` 之后的槽位轮转，避免固定顺序。
- 新建任务从 `current_task->vruntime` 起跑，不从 0 值插队。
- 高优先级任务获得更大 CPU 份额，低优先级任务仍会前进，不会被严格最高优先饿死。

三个常驻任务的权重是 `control=4`、`render=3`、`idle=1`，理论 CPU 份额约 `50% / 37.5% / 12.5%`。

### 3.2 每任务 CPU 时间

- `struct task_struct` 增加 `cpu_ticks` 和 `vruntime`；`struct task_info` 暴露 `cpu_ticks`。
- 每次 IRQ0 且 `prev->state == RUNNING` 时：`prev->cpu_ticks++`、`prev->vruntime += 64 / weight`。
- `task_cpu_total()` 汇总仍存活任务的 `cpu_ticks`，所以 CPU 页各行百分比相加为 100%。
- 调度器选中当前任务自己时，必须把状态恢复为 `RUNNING`；否则一次 yield 会把任务永久留在 READY，PIT 不再给它计费，`vruntime` 不再增长，最终独占 CPU。
- `C` 键（扫描码 `0x2E`）打开全屏 `AEVUM / CPU TIME ACCOUNTING`：PID、TASK、PRI、WT、STATE、CPU%、TICKS、SHARE，底部 PIT TICKS、SWITCHES、PREEMPTIONS。

当前 `BLOCKED` 仍没有超时和 sleep，`task_wake()` 必须由另一个任务显式调用。

### 3.3 当前任务状态写入口

`task_set_current_state(state)` 不是“改一个字段就返回”，而是立刻触发调度：

- `TASK_RUNNING`：当前任务已是 RUNNING，直接返回 0，不产生切换。
- `TASK_READY`：以 `SCHED_YIELD` 进入 `int 0x40`，调度器把 `prev` 置 READY 并选择下一个任务。
- `TASK_BLOCKED`：以 `SCHED_BLOCK` 进入调度；若无其他 READY 任务，调度器恢复 `RUNNING` 并返回错误，和原 `task_block()` 一致。
- `TASK_ZOMBIE`：以 `SCHED_EXIT` 进入调度，`prev` 置 ZOMBIE，`task_reap()` 释放 PID，调用永不返回。

`task_yield()`、`task_block()`、`task_exit()` 都改为调用这个入口，B 键演示因此实际走的就是
`RUNNING -> BLOCKED -> READY -> RUNNING` 的同一套状态写入路径。

### 3.4 FPU / SSE 上下文

- 每个任务栈底部预留 512 字节 FXSAVE 区，16 字节对齐；`task->fpu_state` 指向它，`stack_base` 后移 512 字节，实际可用栈 3.5KB。
- `task_boot()` 先 `fninit`，把初始 FPU/SSE 状态分别存进 `fpu_template` 和 `boot_fpu_state`；新任务从模板复制，不从零初始化。
- 调度器只在 `next != prev` 时执行 `fxsave(prev->fpu_state)`、`fxrstor(next->fpu_state)`；同任务不切换则不动 FPU。
- `loader.asm` 打开 `CR4.OSFXSR/OSXMMEXCPT`，清 `CR0.EM/TS` 并置 `MP`，否则 `fxsave/fxrstor` 不可用。
- 这一节只讲 CPU 状态。地址空间、CR3 和 ring3 在 3.7；`ctx.esp` 只是帧指针，FPU/SSE 是第二块 CPU 状态。

### 3.5 FPU 上下文实验

`F` 键创建 `fpuA` / `fpuB` 两个 CPU 密集型任务，循环里不调用 `task_yield()`；两个任务只在 `XMM0` 里维护自己的标签和计数。`app/fpu/demo/demo.c` 是 `lanes[]`、`active/stop/done[]` 的唯一写者，`app/fpu/render/render.c` 只读快照并画 `CTX OK/LOST`。如果切换漏掉 `fxsave/fxrstor`，标签会串到另一条 lane，屏幕直接判 `CTX LOST`；`F` 再按一次停止并回到机械臂。

全局 `CFLAGS` 使用 `-Os -mno-sse`，只有 `app/fpu/demo` 追加 `-msse2`。这不是为了省事：如果编译器在普通任务代码里生成 SSE 暂存，它会在调度器执行 `fxsave` 前改写 `XMM0`，把任务的标签保存成 0，屏幕上就会看到 `TAG 0 / CTX LOST`。

### 3.6 进程家族树

`kernel/task/family/family.c` 单独维护 `pid -> ppid` 表，`task.c` 只负责在创建和退出时通知它：

- `task_create()` 在发布 READY 前调用 `family_add(pid, current_pid)`，新任务是当前任务的直接子进程
- 内核任务 `task_exit()` 进入 ZOMBIE 后调用 `family_exit(pid)`，只遍历 `ppid == pid` 的直接子进程；带 `proc` 的用户任务不走这条路径
- 重挂目标是 `family_set_reaper(idle_pid)` 设置的 `idle`；若 reaper 是退出任务的子孙，回落到 `init(0)`，避免父子成环
- 这版只描述内核任务树：内核任务没有 exit-status 等待，`task_reap()` 仍立即回收 PID；用户进程的 `fork/exit/wait/reap` 由 `kernel/proc/process.c` 单独提供，不复用 `family` 表

`G` 键展示真实树：`famP` 创建 `famA` / `famB` 后退出，两个子进程被移到 `idle` 下面，右侧事件面板记录父 PID、两个子 PID 和新父亲。`app/tree/render/render.c` 只读 `family_snapshot()` 和 `task_snapshot_pid()`，不直接改关系。

### 3.7 进程模型、地址空间与 ring3

P1 建立用户 PCB 与 `fork/exit/wait/reap` 闭环；P2.1 把地址空间从“固定 4 页 + 固定 AS 槽”推进到“物理页池 + VMA + brk + guard + copyin/copyout”；P2.2 把 `fork` 从 eager copy 改成 COW，并给物理页加引用计数；P3.1 接通用户同步异常的默认终止、信号 pending/SIGCHLD 和 wait status 编码；P3.2 增加用户 handler、signal frame 与 `sigreturn`；P4.1 增加内嵌 flat 镜像 `exec`；P4.2 增加 `argv/envp` 解析、字符串迁移和 SysV 初始栈；P4.3 增加每进程 fd 表、匿名 pipe 与 `pipe/read/write/close` 系统调用，并验证 exec 后 fd 表保留；P4.4 把 fd 0/1 接到 console 字符设备，验证键盘输入、VGA/COM1 输出、fork 继承与 close 边界。职责仍是三分：

- `kernel/proc/process.c`：用户 PCB、PID/PPID、`PROC_LIVE/ZOMBIE`（P10 后 `PROC_DEAD` 仅保留兼容枚举，不再由回收路径产生）、退出码、信号字段、`fork/wait/reap/cleanup` 的唯一写者。它只持有 `address_space *`、`task_struct *` 和内嵌 `proc_fd_table`，不直接改 PTE，也不切上下文、不直接读写 pipe 缓冲。
- `kernel/task/task.c`：任务槽、内核栈、调度和 FPU 的唯一 owner；`task_struct.proc` 只是对 PCB 的反向引用，不反向拥有 PID。
- `kernel/mm/address_space/address_space.c`：PD/PT、VMA、用户页、物理页池、brk、CR3 和缺页修复的唯一 owner。`address_space_create_user()` 从位图池分配 PD/PT/code/data/stack/control 六页；`address_space_clone()` 只分配新 PD/PT，把可写用户页共享为 COW；`address_space_release()` 遍历 PT 逐页归还；`address_space_set_brk()` 增删 heap 页；`copyin/copyout` 通过 VMA + PTE 翻译，不再让内核直接解引用用户指针。
- `arch/x86/cpu/exception/exception.c`：IDT 0/3/6/13 的唯一 owner，记录用户同步异常现场并按信号默认动作终止当前进程；`arch/x86/cpu/fault/page_fault.c` 继续独占 IDT 14，两者不互相安装对方的门。
- `kernel/task/family/family.c` 只保留内核任务树：带 `proc` 的用户任务不再调用 `family_add()`，调度器也不对用户 ZOMBIE 调用 `family_exit()`。`G` 页展示内核任务树，`V` 页展示用户进程树，两者是两套关系，不再互相写。

地址空间和用户进程：

- 内核空间固定使用 `0x10000` 页目录，`0..4MB` 恒等映射保持 supervisor-only；VGA BIOS 影子 ROM `0xC0000..0xFFFFF` 不放进页池。
- 用户物理页池 `0x100000..0x1FEFFF` 共 255 页，位图分配，每页一个引用计数；避开内核 `0x80000..0x96000`、VGA/BIOS 和 `0x200000` 起的任务栈。
- 每个用户空间有独立 PD/PT；用户 VA 固定为 code `0x400000`（RX）、data `0x401000`（RW）、guard `0x402000`（VMA 无 PTE）、stack `0x403000`（RW，栈顶 `0x404000`）、control `0x404000`（R）、heap `0x405000..0x410000`（RW）。`fork` 只分配新 PD/PT，可写用户页共享为 COW，control 页因内核要写停止字也走 COW。
- 6 个 VMA 是 `code/data/guard/stack/control/heap`；`address_space_user_range_ok()` 按 VMA 权限 + PTE present/user/RW 双重校验，`handle_user_fault()` 只对 heap VMA 内、brk 以下的缺页零填并 `iret` 重试，guard/RO/非法地址一律返回 0。
- 用户内核栈来自 `AEVUM_KSTACK_BASE=0x200000` 起的 12 个 4KB 槽位图池：槽 0 顶 `0x201000`，槽 11 顶 `0x20C000`；创建/fork 时 `kernel_stack_alloc()` 取槽，失败路径和 reap 时 `kernel_stack_free()` 归还并整槽清零。每槽底部 512 字节仍是 FXSAVE 区，实际可用 3.5KB。
- `task_create_user_with_pid()` 构造 14 槽中断帧：`cs=0x1B`、`ss=0x23`、`eflags=0x202`，并使用进程先保留的 PID。`task_fork_user()` 复制父进程的 ring3 中断帧、通用寄存器、用户栈和 FPU；子进程帧 `eax=0`，父进程系统调用返回时拿到子 PID。
- `V` 演示创建 A/B/C/D/F 五个 lane：A/B 递增各自的 `0x401000` 计数器，并做 `brk(0x406000)`、`poke(0x405800,"HELP")`、`peek`、越界 `brk(0x500000)`、`poke(guard)`；C 用 `mode=1` 数到 5000 后写 `0xB8000`；D 用 `mode=2` 做四轮 fork/wait：第一轮子进程写 `CHLD` 后 `exit(7)`，第二轮子进程先 `sigaction(SIGFPE,handler,0)` 再 `1/0` 触发 `#DE`，handler 写 `0x401054` 计数，`sigreturn` 回到除零后的指令，最后 `in al,0x60` 触发 `#GP -> SIGSEGV(11)`；第三轮子进程 `eax=13, ebx=1, ecx=argv, edx=envp` 调 `exec(1, argv, envp)`，参数为 `alpha/beta/NULL` 与 `MODE=p42/LEVEL=2/NULL`；新镜像从新栈校验四串后写 `ARGV/ENVP` 并 `exit(10)`；第四轮父 `eax=14 pipe()` 得到 fd 2 读 / fd 3 写，fork 后父关闭 fd 3，子关闭继承的 fd 2 后 `exec(2, {"pipe","writer","FD=3"})`，镜像仍持有 fd 3 并向其写 4 字节 `PIPE` 后 `exit(12)`，父 `wait` 得到 12 后从 fd 2 读回并校验 `0x45505049`，最后关闭 fd 2；F 用 `mode=3` 写 guard `0x402000`。
- P3.2 实测 D 的 PID 7、E1/E2 都复用 PID 8、PPID 7；第一轮 `fork 8 / wait 8 / status 7`，第二轮 `fork2 8 / wait 8 / st 00000009`，V 页显示 `HAND OK`，信号面板 `#DE eip 0040021B sig 8 SIGFPE hdl 1 chld 2 pend 0`。C/F 由 `process_terminate_current(SIGSEGV)` 终止，PCB 行显示 `SIG11`；E2 正常 `EXIT 9`，不再显示 `SIG8`。A/B 继续计数。
- 上述 P3.2 记录保留当时 `exit(9)` 的构建结果；当前 sig 轮加入 EFLAGS 白名单验收，改为 `in al,0x60` -> `#GP -> SIGSEGV(11)`，父 wait 得到 `0x8000000B`。
- A/B/C/D/F 由 render 内核任务通过 `process_create_user()` 创建，E1/E2/E3/E4 是用户父进程 `fork` 创建的进程。P3.2 证明 VMA、brk、guard、copyin/copyout、物理页回收、COW、同步异常默认终止、用户 handler、signal frame 和 `sigreturn`；P4.2 补 `exec` 的 `argv/envp` 解析、字符串迁移和 SysV 初始栈；P4.3 补每进程 fd 表、匿名 pipe 及 exec 后 fd 保留；P4.4 补 console fd 0/1、fork 继承与 close 边界。仍不证明 ELF、文件系统/路径 `open`、console 会话/前台焦点、`kill`、完整 POSIX 信号队列/阻塞管理。
- P4.2 `exec` 的唯一入口是 `process_exec_current(frame,image_id,argv,envp)`，系统调用为 `eax=13`、`ebx=image_id`、`ecx=argv`、`edx=envp`；P4.2 只接受 `image_id==1`，P4.3 增加 `image_id==2`。它先校验 CPL3/LIVE/有 AS，在旧 AS 仍有效时调用 `proc_exec_parse()` 解析两个向量：最多 `PROC_EXEC_MAX_VEC=4` 项，每串最多 `PROC_EXEC_STRING_MAX=32` 字节（31 字符 + NUL），数组必须有 NULL 结尾，超限或不可读直接失败；解析结果只落在内核 `proc_exec_args`，不保留用户指针。随后 `address_space_create_user(image_start,size)` 分配新 AS，`proc_exec_build_stack()` 把字符串和指针数组复制到新用户栈：`strings_base=(0x404000-string_bytes)&~3`、`envp_addr=strings_base-env_words`、`argv_addr=envp_addr-argv_words`、`esp=argv_addr-4`，布局为 `argc, argv[], NULL, envp[], NULL, 字符串区`；2 项参数 / 2 项环境时 `esp=0x403FC8`。exec 只换 AS/镜像，不调用 `proc_fd_table_close_all()`，也不重置 fd 表。
- 切换阶段仍在 `cli` 下 `address_space_switch(new_space)` 写 CR3，`task_set_space()` 更新任务持有的 AS 指针和 `self->space`，重置 `sigactions`/`sig_mask`/`pending`/`sig_handled`，把 iret 帧改成 `eax..ebp=0`、`eip=0x400000`、`cs=0x1B`、`eflags=0x202`、`user_esp=new_esp`、`ss=0x23`，最后释放旧 AS。解析、AS 分配或栈构造任一步失败都释放新 AS、保留旧 AS/frame，返回 -1。
- `struct process` 的 `image_id`：初始 ring3 镜像为 0，`exec` 镜像为 1；`fork` 继承，P10 起 `process_reap()` 先写入全局 exit ring 再清零 PCB，不再保留墓碑。`exec_argc/exec_envc` 也在 exec 成功时写入 PCB，`fork` 继承，`process_snapshot()` 暴露给 V 页。`process_image_id(pid)` 与 `process_exec_counts(pid)` 先查活 PCB，再回退到同 PID 的最新 ring 记录。
- `user/exec/exec.asm` 与 `user/ring3/ring3.asm` 都固定链接到 `0x400000`，由内核 `Makefile` 分别汇编成 `build/user/exec.o` 和 ring3 目标；运行时不读盘，镜像内容直接进内核。exec 镜像先 `getpid` 写 `0x401000`、写 `EXEC` 到 `0x401004`、记录 `esp` 到 `0x401008`，然后从 `[esp]` 读 `argc`，逐字节校验 `argv[0]=alpha`、`argv[1]=beta`、`argv[2]=NULL`、`envp[0]=MODE=p42`、`envp[1]=LEVEL=2`、`envp[2]=NULL`；全部匹配才把 `ARGV/ENVP` 写到 `0x401018/0x40101C`，yield 300 次后 `exit(10)`。失败分支写 `BAD` 并以唯一失败码退出：20 argc、21 argv0、22 argv1、23 envc、24 env0、25 env1，便于 QEMU 直接定位。
- `user/exec-pipe/exec_pipe.asm` 是 P4.3 的 image 2，同样固定链接 `0x400000`。它从 `argv={"pipe","writer","FD=3"}` 解析 fd，校验 `argc=3`、`argv[0]=pipe`、`argv[1]=writer`、`argv[2]=FD=3`；随后向该 fd 写 4 字节 `PIPE`，成功 `exit(12)`。失败分支以唯一码退出：26 argc、27 argv0、28 argv1、29 argv2、30 fd、31 write；数据页 `0x401000` 起记录 pid、`PIPE/BAD`、fd、write 返回值、payload、esp、argc 与 `"PIPE"` 数据。
- **fd 表**：`kernel/proc/fd/fd.c` 是唯一 owner，PCB 内嵌 `struct proc_fd_table fds`；`PROC_FD_MAX=8`，fd 0 为 console 读、fd 1 为 console 写，`PROC_FD_FIRST=2`，pipe 从 2 起分配。每槽只有 `endpoint` 和 `kind`（`CLOSED/PIPE_READ/PIPE_WRITE/CONSOLE_READ/CONSOLE_WRITE`）；`process_fds()` 只暴露表指针，read/write/close 的用户指针校验和 `copyin/copyout` 都在 fd 模块内完成。
- **fd 生命周期**：`fork` 用 `proc_fd_table_copy()` 逐槽复制，只对 pipe kind `pipe_acquire()`，console kind 直接继承；`exec` 不触碰 fd 表；`exit`、`process_terminate_current()` 和 `process_reap()` 都 `proc_fd_table_close_all()`，只对 pipe kind `pipe_release()`；`proc_zero()` 也先关闭再清 PCB，防止槽复用漏引用。新用户进程创建成功后 `proc_fd_console_open()` 安装 fd0 读、fd1 写。
- **pipe 对象**：`kernel/ipc/pipe/pipe.c` 固定 `PIPE_MAX=4` 个对象、每对象 `PIPE_CAPACITY=64` 字节环形缓冲；维护 `refs/readers/writers`，`pipe_acquire()` 按端点加计数，`pipe_release()` 减引用，最后一个引用释放后立即清空并回池。读写都是非阻塞：空读且仍有写端返回 `-1`，写端全关返回 `0`，满写返回 `-1`，成功返回字节数。
- **P4.3 系统调用**：`eax=14 pipe(ebx=user u32[2])` 写读/写 fd；`15 read(ebx=fd,ecx=user_buf,edx=count)`；`16 write(...)`；`17 close(ebx=fd)`。失败统一 `-1`；read 最多 `PIPE_CAPACITY` 字节，write 超过容量或指针不可读直接失败。
- **D 第四轮**：父 `pipe()` 得到 fd 2/3；`fork` 后父关闭 fd 3，子关闭继承的 fd 2 后 `exec(2)`；exec 镜像仍持有 fd 3，写 `PIPE` 并 `exit(12)`。父 `wait` 得到 12 后从 fd 2 读 4 字节，校验 `0x45505049`，关闭 fd 2；V 页写 `P4.3 pipe 8 wait 8 st 0000000C fd 2>3 r4 PIPE OK`，两端释放后 `pipe obj 0`。
- **P4.4 console 设备**：`drivers/console/console.c` 是唯一 owner。`CONSOLE_INPUT_MAX=16`，输入环形队列保存 US ASCII；`console_input_push()` 接收 render 已轮询的 scancode set 1，支持 `0x2A/0x36` 与 `0xAA/0xB6` 的 Shift，release 码和未知键忽略。`read(0)` 非阻塞，空队列返回 `-1`，有数据返回 1..len。`CONSOLE_LINES=8`、`CONSOLE_LINE_MAX=64`、`CONSOLE_WRITE_MAX=64`；`write(1)` 追加行缓存并逐字节 `uart_write()` 到 COM1，X 页只读行缓存渲染。
- **P4.4 X 页演示**：`app/console/demo` 创建 mode 4 用户进程；ring3 先 `fork`，父进程关闭自己的 fd0/fd1 并验证 `read(0)=-1`、`write(1)=-1`，然后设置 `CON!` 并保持存活；子进程继承 fd0/fd1，循环非阻塞读键，读到后写 `CON:<key>` 和 `FD01 OK`，再 `exit(14)`。父进程不调用 `wait`，避免 X 页额外占用轮询；P4.3 的 D 第四轮已经单独验证 `wait`。页面以 `out 14` 与 `child EXIT 14` 判定子进程完成，以 `close0 0 close1 0 r0 -1 w1 -1` 判定 close 边界，以输出行和 UART 字节判定双写通路。
- **P4.4 页面**：X 页是独立全屏模式，在 `proc_render` 的命令键分支之前处理；`X=0x2D` 进入/退出，进入后其他按键进入 fd0。页面显示 pid/child/out、CLOSE OK、close/read/write 结果、输入总数/最后字节/队列/drop、输出总数/UART 字节和 8 行 console 输出；按 `X` 停止父/子后清场回机械臂。
- **PID 复用下的历史证据**：P4.2 与 P4.3 的 exec 子进程都复用 PID 8，单靠当前 PCB 无法稳定区分两行。P4.2 当时在 PCB 里加 `PROC_REAP_HISTORY=2` 的 `reaped[2]`，由 `process_wait()` 在回收前记录 `pid/image_id/argc/envc`；P10 删除这份每进程历史，改由 `process_reap()` 统一写入全局 `exit_ring[4]`。`process_reaped_exec(parent_pid,slot,...)` 按 `ppid` 返回该父进程最近两次退出：slot 1 最新、slot 0 次新，不再固定对应 P4.2/P4.3。
- `AEVUM_AS_MAX` 从 6 提到 8：exec 期间旧 AS、新 AS 和 fork 子 AS 必须同时存在，7 个槽会在第三轮 fork+exec 时耗尽。
- `exception_info` 增加 `handled` 快照：`exception_dispatch()` 在 `process_signal_deliver()` 成功后记录当时的 handler 计数，V 页不再按 PID 扫描进程槽。PID 8 被 exec 子进程复用时，P3.2 的 `sig_handled` 墓碑可能已被 `proc_alloc_slot()` 清掉，按 PID 重查会显示 `hdl 0`。
- `int 0x80` 是 DPL3 中断门：`eax=2` yield、`3` exit(ebx=code)、`4` wait(`ebx=pid,ecx=user status`)、`5` getpid、`6` fork、`7` getppid、`8` brk(ebx=new_brk)、`9` peek(ebx=user ptr)、`10` poke(ebx=user ptr,ecx=value)、`11` sigaction(`ebx=sig,ecx=handler,edx=mask`)、`12` sigreturn、`13` exec(`ebx=image_id,ecx=argv,edx=envp`)、`14` pipe(`ebx=user u32[2]`)、`15` read(`ebx=fd,ecx=user buf,edx=count`)、`16` write、`17` close(`ebx=fd`)。`wait` 仍用 `task_yield()` 轮询；`copyout` 写 status，不直接解引用用户指针；fd 调用的用户指针校验在 fd 模块内完成。
- 同步异常入口在 `loader.asm`：`#DE/#BP/#UD` 没有 CPU error code，stub 先补 `err=0` 再压 vector；`#GP` 由 CPU 压 error code，stub 只压 vector；四条路径共用 `exception_common`，帧布局与 `struct irq_frame` 对齐。
- `exception_dispatch()` 的 CPL3 路径记录 `pid/cs/vector/sig/eip/err/cr2/comm` 后先调用 `process_signal_deliver()`：有用户 handler 时写 signal frame 并返回同一 `irq_frame`；没有 handler 或 frame 写入失败才调用 `process_terminate_current(sig)`。`#DE -> SIGFPE`、`#BP -> SIGTRAP`、`#UD -> SIGILL`、`#GP -> SIGSEGV`。CPL0 的非 #PF 同步异常没有 fixup，进入 `AEVUM / KERNEL TRAP` 后停机。
- 信号状态：`pending` 用 `1u << (sig-1)`；子进程正常退出或被信号终止都会给 LIVE 父进程置 SIGCHLD。`process_wait()` 成功回收 ZOMBIE 后清父进程 SIGCHLD pending；P10 起 `process_reap()` 先把 `term_sig/exit_code/comm` 等摘要写进 exit ring，再 `proc_zero()`，V 页改读 ring 的最新记录。
- 每进程 `sigactions[32]` 保存 `handler/mask/flags`，`sigaction` 只接受 1..31 和用户 VA；`fork` 复制 handler 表与 mask，不复制 pending。`sig_mask` 只随 signal frame 保存/恢复，不做阻塞。
- wait status：正常退出 `exit(7)` 仍返回 `7`；默认信号终止返回 `0x80000000 | sig`，`#DE` 为 `0x80000008`。`PROC_WAIT_EXIT_CODE()` 取低 8 位，`PROC_WAIT_SIGNAL()` 取低 7 位信号号。
- PID 复用：`process_fork()` 从 exit ring 取该父进程最近退出的直接子 PID，再 `task_pid_reserve_hint()`；不再依赖 DEAD 墓碑。V 页按 `comm[4]=='C'/'F'` 判 FAULT/GUARD，不按旧 lane PID 猜。
- 调度记账：`task_schedule_irq()` 对 `int 0x40` 的 `SCHED_YIELD` 也按 `WEIGHT_QUANTUM / weight` 记 vruntime，防止 `wait` 轮询的父进程一直保持最低 vruntime 而饿死其他 lane。
- `V` 页直接读 `process_snapshot()`：列为 `PID PPID ST EXIT CR3 AS PGS/C BRK COMM`；`EXIT` 列对 `term_sig` 显示 `SIG11/SIG8`，正常退出显示 `EXIT 9/10/12`。P10 起回收后 PCB 立即清零，exec 子进程的 `image_id=1/2` 不再保留在墓碑；`SLOT` 页底部 `exit <pid> st <status>` 改读全局 exit ring 最新记录。另有 VMA 摘要、heap/guard 结果、COW 统计、`PHYS PAGES used/total`、`pipe obj`、`int 0x80 traps`、fork/wait 摘要、#PF 面板、`#DE` 面板（含 `hdl` handler 计数）、`P4 exec` 面板（`arg/env` 计数）、`P4.3 pipe` 面板（fd 2>3、r4、`PIPE OK`）和 `SIGCHLD n pend` 行。
- `page_fault_dispatch()` 的用户路径先 `address_space_handle_user_fault()`；修好 heap 缺页就返回原帧重试，否则 `process_terminate_current(SIGSEGV)` 再 `task_exit()`，所以 C/F 的 `EXIT` 是 `SIG11`。内核态受控探针条件不变：`probe_armed`、`CR2=0x00400000`、CPL0、`ERR.P=0`、`CR3=内核 PD`。
- 调度器 `task_reap()` 只自动回收没有 `proc` 的内核任务，并调用 `process_reap_orphans()` 回收没有活父进程的用户 ZOMBIE；`process_reap()` 统一释放任务槽、地址空间、PID 和内核栈，P10 起再把退出摘要写入全局 exit ring 并清零 PCB。

### 3.8 V 页分页与观测面（P5.2）

P5.2 把 `V` 页从单体渲染推进为“UI 状态 + 页面绘制”分离，并没有新增第二套进程/页表状态：

- `app/user/page/page.c` 只持有 `page_mode`、`page_slot`、`page_first`；`USER_PAGE_COUNT=4`、`USER_PAGE_ROWS=10`。`user_page_key()` 是 `V` 页扫描码的唯一解释者，`app/arm/app/app.c` 只在 `user_live` 时转发。`Tab` 循环，数字 `1..4` 直达，`Up/Down` 移槽，`PgUp/PgDn` 滚 10 槽，`Home/End` 跳首尾；`0xE0` 前缀在 page 层吞掉。
- 页面分派在 `render.c`，子页在 `slots.c/tree.c/address.c/fd.c`；`draw.c` 唯一负责 `put_dec/put_hex`、进程状态名/颜色、VMA kind 名和 fd kind 名。`render.c` 不再复制格式化逻辑。
- `SLOTS` 用 10 行窗口覆盖 12 个 PCB 槽，列 `SLOT/PID/PP/ST/TK/EX/ASID/PGS/COMM`；选中槽详情列 KSTACK TOP、CR3/ASID/PGS/C/BRK/VMA、image/argc/envc/switches/ticks、信号、children 的 live/zomb/dead 与 WAITER、池统计。
- `TREE` 按 PPID 递归画用户进程树，根 `R0`、子节点 `+depth`；每行 `CH` 统计直接子进程数、`W` 统计 ZOMBIE 子进程数；visited 防环，未访问节点补画为 root。
- `ADDRESS` 列 6 条 VMA 的 START/END/FLAGS 与真实 PTE R/W 探针，另有 COW/PHYS、信号、exec/reap 历史、COW last、children/WAITER；底部保留 P3/P4 验收字。
- `FD/SIG` 列 8 个 fd 槽的 kind/open、fd 打开数、pipe 端点数、信号、最近 `#DE`、最近 `#PF`、pipe 对象数、children/WAITER；`proc_fd_snapshot()` 只交 `used/kind`，不暴露 pipe 指针。
- `process_slot_space()` 与 `process_slot_fd_info()` 让页面按 PCB 槽取 AS/fd；FREE 槽返回空。`process_slot_used()` 只数 LIVE/ZOMBIE，`POOL proc` 另行显式统计 `live+zomb+dead`；P10 起回收槽直接变 FREE，`dead` 固定为 0。
- ZOMBIE 观察窗口由 D lane 在父 `wait` 前执行 `0x4010D0=262144` 次 yield 提供；子进程退出后保持 ZOMBIE 数秒，父随后仍执行原 wait/COW 验收。QEMU 实测 `PID 8 slot 4 PP 7 ST ZOMB EX 7`、`PID 7 CH 1 W 1`、窗口 `3-12/12`；wait 完成后 `TEST wait/cow/hand/exec/pipe` 全部 `OK`。

边界：32 位、平坦段、单核、255 页固定物理池的最小实现。没有 ELF 加载、文件系统、路径 `open` 或 console 会话/前台焦点，也没有多核；`exec` 只接受内嵌 flat 镜像 1/2，`argv/envp` 只支持最多 4 项、每串最多 31 字符，不是通用装载器。fd 表只有 8 槽，fd 0/1 是单个全局 console 的读/写端点，pipe 池只有 4 个对象、每对象 64 字节且非阻塞，不具备阻塞队列、命名 pipe 或文件语义。信号已有每进程 handler 表、signal frame、`sigreturn` 和 SIGCHLD pending，但没有 `kill()`、信号排队或真正阻塞的 mask；`#DE` 只解码 `F6/F7`，其他同步异常直接 `ret` 会重试 faulting 指令。`fork` 是 COW，但 `wait` 是 yield 轮询；`family` 和 `process` 是两套树；非探针内核 trap 仍终止性停机。

### 3.9 100 轮 fork/wait 压测（P5.3）

P5.3 在 P5.1 的 `Y` 池页外壳上增加 `S` 模式，不新增页面、不新增第二套计数：

- `include/app/pool/demo.h` 只增加 `POOL_STRESS_ROUNDS=100`、`pool_demo_start(int stress)` 与 `pool_demo_is_stress()`；`pool_demo_start` 仍唯一持有 `poolA/stressA` 的创建、模式写入和首次 yield，`stress ? 6u : 5u` 决定 ring3 压测还是 P5.1 池压力。
- `user/ring3/ring3.asm` mode 6：父进程 100 轮 `eax=6 fork`，子进程直接 `eax=3, ebx=7 exit(7)`；父进程以本轮返回子 PID 调 `eax=4 wait`，校验返回 PID 等于子 PID、`0x401108` status 等于 7，首轮子 PID 写 `0x401100`，后续 99 轮必须与首轮相同（PID 复用）。全部通过后写 `0x4010C4="POOL"` 并保持存活，按 `S` 停止时 `exit(18)`。
- 压测复用 P5.1 数据布局，不复制结构体：`0x4010C0` 是已完成轮次，`0x4010C4` 是完成魔数，`0x4010C8` 是只执行一次标记，`0x401100/0x401104/0x401108` 是首 PID/末 PID/wait status。页面仍由 `app/pool/render/render.c` 唯一绘制；`pool_demo_child_count()` 在 stress 下返回 0..100 轮次，并跳过 8 项 PID 缓存循环，避免越界。
- 页面复用现有池统计，不额外调用 `process_live_count/process_slot_used/address_space_slot_used/kernel_stack_used`：`round 100/100 first 5 -> 5 live 1 state STRESS OK`，`PHYS 6/255 proc 1/12 AS 1/12 KSTK 1/12`。`state STRESS OK` 只在魔数写入后出现；任何一轮 wait 返回 PID/status 不符或 PID 未复用，轮次停在 `<100`、不写魔数，页面显示 `RUN`。
- 构建预算：`Makefile` 的 C 目标增加 `-ffunction-sections -fdata-sections`，链接增加 `--gc-sections`，按 `ENTRY(start)` 保留可达函数/数据。P9 clean 构建为 77,160 字节，上限 98,304 字节。

### 3.10 P6.0 细节收口

P6.0 不新增页面、不合并两套树，只修已有进程/家族树的语义和显示边界：

- `process_wait(pid, status)`：`pid > 0` 时先用 `proc_is_direct_child()` 检查 `LIVE|ZOMBIE` 直接子进程；不是子进程或已经不存在立即返回 -1。`pid <= 0` 等待任意直接子进程。扫描条件从 `pid >= 0` 改为 `pid > 0`，因此 `waitpid(0)` 不会再误等 PID 0。
- `proc_orphan_children()`：父进程退出或异常终止时，同时把 `LIVE` 和 `ZOMBIE` 的直接子进程 `ppid` 改成 0；`process_reap_orphans()` 仍负责回收无活父的 ZOMBIE。每次有子进程被改挂，写 `last_orphan`：`valid/seq/from/to/child_count/children[4]`；`process_last_orphan()` 只读导出。
- V 页 TREE：`tree.c` 的节点上限从 row 21 收到 row 19，row 20/21 画 `ORPHAN from N to 0 children N` 与 `kids pid,pid +N more`；row 22 保留 TREE 统计，row 23/24 保留公共底栏。
- G 页：`draw_event()` 的子进程行从 3 行扩到 4 行（row 8..11），`reaper` 下移到 row 12；`child_count > AEVUM_FAMILY_EVENT_CHILDREN` 时在 row 13 显示 `+N more`，总数仍显示原 `child_count`。
- 当前速度基线另见 `PERFORMANCE.md`：100 Hz PIT，4.14 秒窗口 `SWITCHES +129,890`、`PREEMPTIONS +384`，control/render/idle 50/38/12；P9 clean `kernel.bin=77,160`，距 98,304 上限余 21,144B。

### 3.11 P7.4 主线程不 join 的整组回收

P7.4 不改 clone/join 语义，只把“主线程退出后没人 join，最后由最后线程触发整组回收”补成可验收路径：

- D lane 在 P7.3 成功后 fork 一个子进程。子进程主线程 `gettid`，再 `clone` worker A 与 worker B；主线程只写 `0x4011D4=1` 退出标记，然后 `thread_exit(0)`。组内仍有 3 个活线程，所以当前任务只转 ZOMBIE，进程保持 LIVE。
- worker A 等标记后直接 `thread_exit(5)`；worker B 等标记后 `thread_join(A_tid, &status)`，校验 join 返回 0、status 5，写 `GRP4`，再作为最后活线程 `thread_exit(7)`。此时 `task_process_live_threads(self)<=1`，进入 `process_exit_current()`。
- 父进程 `wait` 得到子 PID、status 7，写 `MGRP`；`process_reap()` 调 `task_release_process_threads()`，把主 ZOMBIE、A、B 三个任务槽/内核栈一次释放，再释放 AS。
- `process_wait()` 与 `process_thread_join_current()` 的轮询从 `task_yield()` 改为 `task_yield_wait()`：普通 yield 不记 vruntime，只有等待轮询先记 `WEIGHT_QUANTUM / weight` 再切走。修复前 `wait` 不记账，D 以最低 vruntime 反复抢占，spawn 子进程被饿死；全量 yield 记账又让 D 的 26 万次 yield 把 vruntime 抬高，D 反而长期得不到 CPU。P7.4 当时按“只记等待轮询”折中，QEMU 已验证 spawn 与 P7.4 都能推进；P7.5 已改为真正阻塞，不再依赖轮询记账维持公平。
- `process_snapshot()` 在 `has_task` 分支改用 `task_info.stack_top`，避免主线程被 join 后展示过期 `process->stack_top`；P7.4 主线程未被 join，但快照口径保持一致。
- V 页 ADDRESS 第 20 行追加 `grp` 标签和值，读取 `0x4011F8` 的 `MGRP`；列位置 74/78，80 列边界内收尾。

### 3.12 P7.5 阻塞 wait/join 与 lost wake 防护

P7.5 把 P7.4 的等待轮询换成真正的 `BLOCKED -> WAKE`，同时保留“条件重查”：

- `task_block_until(ready, ctx)`：`pushf` 保存 flags 后 `cli`；调用 `ready(ctx)`。返回非 0 表示条件已满足，恢复 flags 返回 0；否则写 `current_task->state=TASK_BLOCKED`、`sched_reason=SCHED_BLOCK`、`sched_failed=0`，再 `int $0x40`。从 `cli` 到调度门之间没有 PIT，也没有其他任务可运行，因此“重查”和“进入阻塞”是不可分割窗口。
- `process_wait()` 的 `proc_wait_ready()`：有可回收 ZOMBIE 子进程、指定 PID 已不是直接子进程、或没有子进程时返回 1；`thread_join` 的 `proc_join_ready()`：目标不存在、detached、或 ZOMBIE 时返回 1。外层 `for(;;)` 被唤醒后继续走完整扫描、错误路径或回收路径。
- 调度器挂接：`task_schedule_irq()` 在 `prev->state == TASK_ZOMBIE`、`fpu_save(prev->fpu_state)` 之后、`task_reap()` 之前调 `process_notify_task_zombie(prev->proc)`。此时目标任务不能再运行，`proc` 指针尚未被清；等待者重查一定能看到 ZOMBIE，避免在 `process_thread_exit_current()` 提前唤醒造成的 lost wake。
- `process_notify_task_zombie()` 先 `task_wake_process(proc)` 唤醒同组 join 等待者；若 `proc->state == PROC_ZOMBIE` 且 `ppid>0`，再找父进程并唤醒父进程组，覆盖 `wait`。
- 全局 `wait_block_total / wait_wake_total / join_block_total / join_wake_total` 只统计 wait/join 的实际阻塞与唤醒，不含 idle；`process_block_stats()` 导出。
- ring3 P7.5 轮次：父 fork 后立即 `wait`（子仍 LIVE，阻塞）；子主线程 `clone` worker 后立即 `thread_join`（worker 仍 LIVE，阻塞）；worker 等 `0x401208=1` 后 yield 1024 次并 `thread_exit(4)`；子主线程 join 得到 4，写 `BLK5`，`thread_exit(9)`；父被唤醒得到子 PID/status 9，写 `WBLK`。
- V 页第 15 行 `blk wait_blocks/join_blocks`，第 21 行 `blk OK`；`blk OK` 要求 `WBLK == 0x57424C4B` 且四个阻塞/唤醒计数全部非零。

### 3.13 P8 动态内核线程

P8 把“内核任务只能启动时静态创建”这条限制拆掉：

- `task_create_kernel_arg(priority,name,entry,arg,stack_top,&task)` 与 `task_create()` 共用 `task_create_common()`，但额外写入 `kernel_entry/kernel_arg/kthread=1`。初始中断帧仍进入 `task_kernel_arg_entry()`，由 trampoline 读当前任务的 fn/arg，调用后再 `task_exit()`；没有改初始帧的 GPR 约定。
- `kthread_create()` 先在 `kernel_stack_alloc()` 取栈，再建任务；任务创建失败时立即 `kernel_stack_free()` 回滚。只允许 `task_process_current()==NULL` 的 ring0 任务调用。
- `kthread_exit(code)` 只允许 `task_current_is_kthread()` 为真，写 `exit_code` 后 `task_exit()`；静态 control/render/idle 误调用会 `cli; hlt`，不会变成无人回收的 ZOMBIE。
- `task_reap()` 对 `state==TASK_ZOMBIE && proc==NULL` 的槽增加 `!kthread` 条件，动态 kthread 优先留给 joiner；无人 join 时由 P9 的 grace reaper 兜底。
- `kthread_join()` 先 `task_set_kthread_wait(tid)`，再进 `task_block_until()`。`kthread_join_ready()` 在 `cli` 窗口内重查：目标不存在/已不是 kthread/已 ZOMBIE 都返回 1，外层再区分错误或回收。调度器在 `prev->kthread` 变 ZOMBIE 后调用 `task_wake_kthread_waiters(prev->pid)`，只唤醒等待该 TID 的任务；唤醒时保留 `kthread_wait_tid`，等 `kthread_join()` 真正回收后再清。
- `task_reap_kthread(tid)` 校验目标仍是 kthread ZOMBIE，依次 `kernel_stack_free(stack_top)`、`pid_free(pid)`、`task_zero()`；`task_zero` 同时清 kthread 标记、等待 TID、`zombie_ticks`、fn/arg。
- control 优先级 0（P11.9 起最高权重 8），启动时创建优先级 3（最低权重 1）的 `kping`，它 yield 192 次后 `kthread_exit(5)`；control 先进入 join 的 BLOCKED 再让目标运行。P8 页面证据为 `kthr 4 s5 OK`，后由 P9 扩展为 `kt 4 s5 a1 OK`。

### 3.14 P9 未 join kthread 的 grace 兜底

P9 补的是 P8 留下的真实泄漏：`kthread_exit()` 后没有人 join 的 ZOMBIE 会永久占住任务槽、TID 和 4KB 动态栈。

- `task_struct` 增加 `u32 zombie_ticks`，`task_zero()` 清零；`task_schedule_irq()` 在 `SCHED_EXIT` 把任务转 ZOMBIE 时写 `tick_total`。
- `kthread.c` 定义 `KTHREAD_ZOMBIE_GRACE_TICKS=100u`。100Hz PIT 下是 1 秒：`kthread_create()` 返回 TID 后，创建者仍有调用 `kthread_join()` 的窗口。
- 调度器在 `task_reap_detached()` 之后、`process_reap_orphans()` 之前调用 `kthread_reap_unjoined()`；它把 `task_tick_total()` 和 grace 传给 `task_reap_unjoined_kthread()`。
- `task_reap_unjoined_kthread(now, grace)` 只扫描 `TASK_ZOMBIE && kthread`，跳过 `current_task` 和 `now - zombie_ticks < grace` 的目标；再扫全部非 UNUSED 任务，只要任一 `kthread_wait_tid == target->pid` 就跳过，保证有人正在 join 时绝不抢收。
- 无人等待且过 grace 时，依次 `kernel_stack_free(stack_top)`、`pid_free(pid)`、`task_zero()`，返回回收数量。`kthread_reap_unjoined()` 把数量同时累加到 `reaped_total` 和 `auto_reaped_total`，`live = created - reaped` 仍守恒。
- `task_wake_kthread_waiters()` 只把 joiner 置 READY，不在此处清 `kthread_wait_tid`；`kthread_join()` 在 `task_reap_kthread()` 成功后才清，失败路径也清。否则“已唤醒但还没取走退出码”的 joiner 可能被兜底 reaper 抢先，join 返回 -1。
- 策略边界：grace 过后才来 join 的调用者得到 -1。这不是 join 超时，而是“没有人等在 grace 内”的自动回收；正常 join 仍先拿退出码并回收，不走兜底。

P9 的内核自测仍由 control 启动时执行一次：

- 保留 `kping` 的 join 用例：TID 4、192 次 yield、退出 5；control 在 `task_block_until()` 上实际阻塞。
- 新增 `korph`：只 yield 8 次，然后 `kthread_exit(6)`，故意不 join。
- control 等 140 tick（大于 100 tick grace），再检查 `status==5`、`kernel_stack_used()` 回到创建前、`join_blocks>0`、`reaped==2`、`auto_reaped==1`、`live==0`。
- 主页面右下显示 `kt 4 s5 a1 OK`：`s5` 证明正常 join 没被抢，`a1` 证明兜底路径真的回收了 1 个 kthread，`OK` 是上述整组断言的结果。


## 四、内存与构建预算

| 地址 | 用途 |
| --- | --- |
| `0x80000` | 内核镜像的临时落点：两段 LBA 读先进这里，开分页后由 `boot.asm` 整块搬到 `0x100000`，随即归还 BIOS |
| `0x80000..0x90000` | boot 第一段 LBA 读取：128 扇区（64KB）窗口 |
| `0x90000..0x9E000` | boot 第二段 LBA 读取：112 扇区（56KB）窗口 |
| `0x100000..0x12068C` | 内核镜像与 BSS（当前 `kernel.bin` 110,760 字节，`__bss_start=0x11B0C0`、`__bss_end=0x12068C`）；到内核栈池 `0x200000` 都是余量 |
| `0x9000..0x9FFF` | `render` 任务栈（栈顶 `0xA000`） |
| `0xA000..0xAFFF` | `idle` 任务栈（栈顶 `0xB000`） |
| `0xB000..0xBFFF` | 内核主线程栈（栈顶 `0xC000`） |
| `0xC000..0xCFFF` | `probe` 任务栈（栈顶 `0xD000`） |
| `0xD000..0xDFFF` | `spinA` 任务栈（栈顶 `0xE000`） |
| `0xE000..0xEFFF` | `spinB` 任务栈（栈顶 `0xF000`） |
| `0x1FF000..0x1FFFFF` | `control` 任务栈（栈顶 `0x200000`） |
| `0x200000..0x2BFFFF` | 用户进程内核栈池：12 个 4KB 槽，栈顶 `0x201000..0x20C000`；槽 0..4 示例 A..E，槽 5..11 由位图按需分配 |
| `0x10000 / 0x11000` | 内核页目录 / 页表（0–4MB 恒等映射） |
| `0x13000..0x13FFF` | `K` 探针恢复用的 PDE 1 页表 |
| `0x14000..0x14FFF` | `K` 探针恢复用的诊断页（承接 `0x00400000` 写） |
| `0x15000..0x15FFF` | LAPIC/HPET/IOAPIC 的 MMIO 恒等映射页表，PDE `0x3FB` 覆盖 `0xFEC00000..0xFF000000` |
| `0x12000..0x127FF` | 256 项 IDT（0x20 IRQ0、0x40 软件调度门、0x80 ring3 系统调用门） |
| `0x8FC80..0x8FCBF` | 内核 GDT（6 项） |
| `0x93020..0x93088` | TSS（`esp0/ss0`） |
| `0x100000..0x1FEFFF` | 用户物理页池，255 页位图分配 |
| `0x400000` / `0x401000` | 用户 code RX / data RW |
| `0x402000` | guard：VMA 存在但无 PTE |
| `0x403000` / `0x404000` | 用户 stack RW（栈顶 `0x404000`）/ control R |
| `0x405000..0x410000` | 用户 heap，`brk` 从这里增长 |
| `0x20000` | VGA 影子显存 |
| `0x30000` | 串口帧快照（只在机械臂画面被写；`D` 面板活跃时渲染不跑，也不上报） |
| `0x16000..0x19FFF` | virtio-blk 队列区 `AEVUM_VIRTIO_VQ`：desc 4KB + avail 1KB + used，`QueueNum=256` 时 used 尾到 `0x18804` |
| `0x800..0x9FF` | 交棒跳板 `chain16.bin`（`org 0x800`，代码区 < `0x200`） |
| `0xA00..0xA87` | 跳板自己的 17 项 GDT（`bin` 偏移 `0x200`） |
| `0x6000..0x61FF` | 交棒用 MBR 副本（选中盘 0 扇区，跳板按它认 BIOS 盘号） |
| `0x610` / `0x6200` | `PROBE_FLAG`（1=按内容认盘）/ `MBR_READ_BUF`（跳板逐号试读缓冲） |
| `0xB8000` | VGA 文本显存 |

`boot.asm` 先读 128 个扇区到 `0x80000`，再读 112 个扇区到 `0x90000`，合计 240 个扇区，因此 `kernel.bin` 上限为 122,880 字节。
当前 clean 构建 110,760 字节，镜像余量 12,120 字节；开分页后这 240 扇区整块搬到 `0x100000`，BSS 从 `0x11B0C0` 到 `0x12068C`，由 loader 按 `__bss_end` 清零。
基址抬到 1 MiB 之后，BSS 不再碰 240 扇区读窗口（`0x9E000`）也不碰 SeaBIOS 的 EBDA（`0x9FC00`），到内核栈池 `0x200000` 还有约 992KB 余量；再加全局对象前先看 `make` 的输出和 `nm kernel.elf | grep __bss`，超过上限时扇区数、`kernel.ld`、`config/memory.h`、`boot.asm` 的搬运长度要一起改。BSS 与 `render` 栈 `0x9000`、VGA `0xB8000`、VGA BIOS 影子 ROM `0xC0000` 仍不重叠。
`kernel.bin` 由 `kernel.elf` 经 `objcopy -O binary` 生成，保证 loader 与 C 看到的 `__bss_start`/`__bss_end` 一致。
若继续增长，先加 `boot.asm` 扇区数，同时同步 `kernel.ld` 与 `config/memory.h` 的 `AEVUM_KERNEL_END`，并确认 BSS 不越过内核主线程栈底 `0xC000`。`AEVUM_TASK_STACK_MIN=0x8000`，
`AEVUM_TASK_STACK_MAX=0x20C000`，`AEVUM_KSTACK_COUNT=12`，`AEVUM_TASK_STACK_SIZE=0x1000`，`AEVUM_AS_MAX=12`，`PROC_MAX=12`，`TASK_MAX=16`，`AEVUM_PHYS_POOL_BASE=0x100000`，`AEVUM_PHYS_POOL_END=0x1FF000`。

## 五、验收

```sh
make clean && make all
wc -c kernel.bin          # 必须 <= 122880
timeout 10 qemu-system-i386 -accel tcg -drive format=raw,file=disk.img \
  -display none -serial file:/tmp/robot-serial.bin -no-reboot
xxd -l 4 /tmp/robot-serial.bin   # 期望 a5 5a 01
```

通过标准：

- `kernel.bin` 不超过 122,880 字节，链接无 undefined symbol；当前 clean 构建 110,760 字节。
- QEMU 不 triple fault，串口首帧为 `a5 5a 01 ...`。
- 屏幕出现机械臂、目标点、轨迹和右侧 `ARM STATUS` 面板；标题显示 `PIT 100Hz | P/B/T/C/F/G/V/K`，面板出现 `px` 抢占计数和每任务 CPU 百分比。
- 空格扫描码 `0x39` 可切换零空间；每 420 帧自动切换。
- 按 `P`（扫描码 `0x19`）创建 `probe` 任务，画面显示 PID（首次为 4）和 `PIT PREEMPTIONS` 计数；探针循环不调用 `task_yield`，计数仍持续增长，证明 IRQ0 真的抢占了 CPU 密集型任务。任务退出后 `P3/31` 回到 3，再按 `P` 仍分配 PID 4，证明 ZOMBIE 回收与 PID 复用。
- 按 `B`（扫描码 `0x30`）让 `idle` 任务执行 `task_block()`，面板第三行从 `3id r` 变成 `3id B` 并出现 `BLOCKED` 提示；再按 `B` 调 `task_wake()`，变回 `3id r`，证明 `RUNNING -> BLOCKED -> READY` 两条边成立。
- 按 `T`（扫描码 `0x14`）进入全屏 `PREEMPTION DUEL`：创建 `spinA` / `spinB` 两个 CPU 密集型任务，循环里都不调用 `task_yield()`；两条 lane 的 `STEP` 同时增长，80 格抢占磁带出现青/洋红交替条纹，`PIT PREEMPTIONS` 持续增加。再按 `T` 停止，两个任务经 `task_exit()` 退出，画面恢复机械臂，面板回到 `P3/31`。
- 按 `C`（扫描码 `0x2E`）进入全屏 `AEVUM / CPU TIME ACCOUNTING`：正常机械臂负载下三行任务的 `CPU%` 约为 `57% / 43% / 0%`，idle 的 `TICKS` 应保持为 0，`IDLE hlt` 也为 0；`TICKS` 每秒增长，`PIT TICKS` 等于三行 `TICKS` 之和；再按 `C` 返回机械臂，帧号和 `sw` 继续增长。
- 按 `I`（扫描码 `0x17`）启动 P11.4 idle 探针：control/render 主动 `task_block()` 40 tick，idle 成为唯一 READY 并执行 `sti; hlt`。再按 `C` 查看，`IDLE hlt` 应大于 0（本轮实测 39），idle `TICKS` 同步增加；探针结束后继续运行，`IDLE hlt` 不再增长，证明 idle 只在没有非 idle READY 时被选中。
- P11.5 时间片验收：C 页应显示 `QUANTUM 4t`；普通协作负载 `EXP` 可以为 0，因为 `task_yield()` 重置整片。按 `T` 进入 CPU-bound duel 后，`PIT PREEMPTIONS` 应以约 4 tick 一次的节奏增长；停止 duel 后 C 页 `PREEMPTIONS` 与 `EXP` 应同步增加，本轮为 100/100。I 键探针后 `EXP` 会比 `PREEMPTIONS` 多，因为 idle 片到期后仍被选回；本轮 109 对 100。
- P11.6 等待队列验收：C 页应显示 `WQ blk <n> one <n> all <n> dep <n>`；P11.3 image 3 的三段旧测试仍通过，新增三个延迟 20/40/60 tick 的子进程在 data pipe 上同时阻塞，`dep` 必须至少为 3，`one` 必须大于 0。父进程按 A/B/C 逐个放行后，三个子进程回写的 id 必须严格为 `1/2/3`；成功时 image 3 退出 0，V 页 ADDRESS 显示 `REAP1 6 img 3 a0 e0` 与 `io OK`。本轮实测 `WQ blk 9 one 8 all 0 dep 3`；`all 0` 是预期，因为本轮没有走到“关闭/EOF 时仍有等待者”的广播路径。
- P11.7 EINTR 验收：C 页应显示 `EINTR <n>` 且 `n>0`；image 3 的五段 SIGCHLD 打断（sleep、read_block、write_block、wait_timeout、thread_join）都必须收到 -3；随后 wait/join 必须成功拿到状态 0/7/0，image 3 退出码必须为 0。V 页 ADDRESS 的 `REAP1 6 img 3 a0 e0` 与 `SIG pending 00000000` 同时成立。P11.7 实测 `EINTR 7`、`SLEEP b 18 w 14 tmo 16`、`IO b 11 w 8 tmo 1`、`WQ blk 11 one 8 all 0 dep 3`。
- P11.8 kill 验收：image 3 必须先通过 P11.3/P11.6/P11.7 的旧五段，再依次通过 kill-SIGINT-EINTR（子 sleep 返回 -3、handler 计数 1、exit 0）、SA_RESTART（子 sleep 返回 0、handler 计数 1）、SIGTERM 默认终止（父 wait status `0x8000000F`）、CPU-bound 异步 handler（子 exit 90）四段；成功输出 `P11.8 KILL OK` 后 exit 0。V/ADDRESS 必须显示 `REAP1 6 img 3 a0 e0`、`SIG pending 00000000`；SLOT 页底部的 `exit 10 st 0` 是 exit ring 历史，不是本次 D 的退出码。本轮实测 `EINTR 7`、`SLEEP b 18 w 14 tmo 16`、`IO b 11 w 8 tmo 1`、`WQ blk 11 one 8 all 0 dep 3`，P5.3 `round 100/100 ... STRESS OK`。
- 按 `F`（扫描码 `0x21`）进入全屏 `AEVUM / FPU CONTEXT LAB`：`fpuA` / `fpuB` 两个 CPU 密集型任务同时推进 `COUNT`，`TAG` 始终分别为 `A11CE` / `B22CE`，两条 lane 都显示 `CTX OK`；`SWITCHES` / `PREEMPTIONS` 持续增长。再按 `F` 停止，画面恢复机械臂。
- 按 `G`（扫描码 `0x22`）进入全屏 `AEVUM / PROCESS FAMILY TREE`：`famP` 下面先出现 `famA` / `famB`；约 1.5 秒后 `famP` 退出，两个子进程移到 `idle` 下面，右侧 `LAST REPARENT` 显示 `parent`、`children`、子 PID 和 `reaper`。再按 `G` 停止，画面恢复机械臂。
- 按 `V`（扫描码 `0x2F`）进入全屏 `AEVUM / V PAGE OBSERVABILITY / P5.2`：默认 `page 1/4 SLOTS`，10 行窗口显示 `window 1-10/12`，`SLOT 0..9` 同时出现；选中槽显示 KSTACK/CR3/BRK/VMA、image/argc/envc/switches/ticks、信号、children 与池统计。P10 抓屏中父 wait 前 `SLOT 4 PID 8 PP 7 ST ZOMB EX 7`，wait 后同一槽变 `FREE`，`POOL proc 3/12 live 3 zomb 0 dead 0`，`exit 8 st 9` 来自 exit ring；这证明 PCB 已清零且退出摘要仍可读。
- A/B 的 `brk(0x406000)` 返回 `0x406000`；heap `0x405800` 写入 `HELP` 后 `peek=0x48454C50`、`poke=1`；越界 `brk(0x500000)` 返回 `0xFFFFFFFF`；`poke(guard 0x402000)` 返回 0。
- D 第一轮 fork 后父子共享用户页，子进程写 `CHLD` 到 `0x401038` 后 `exit(7)`；父进程 wait 后读回 fork 前写的 `PAPA`，`0x401040` 写 `COW` 魔数，页面显示 `WAIT OK 7 / COW OK`。第一轮 COW 行为 `forks 2 shared 8 live 2 breaks 4 last AS4 old 00115000 -> 00118000`。
- `userC` 的 `mode=1` 数到 5000 后写 `0xB8000`，`userF` 的 `mode=3` 直接写 guard `0x402000`；C 行 `FAULT / SIG11`，F 行 `GUARD / SIG11`，`#PF` 面板 `pid6 cr2 000B8000 err 00000007 count 3`；A/B 的计数器继续增长，证明故障只杀死当前用户进程。
- `userD` 第二轮 `fork2` 返回 8；子进程先 `sigaction(SIGFPE,handler,0)`，再 `1/0` 触发 `#DE`，signal frame 进入 handler、`sigreturn` 返回 `0x40021D`，父进程 `wait 8` 得到 `st 8000000B`，页面显示 `HAND OK`；信号面板显示 `#DE 1 pid 8 eip 0040021B sig 8 SIGFPE hdl 1 chld 2 pend 00000000`。
- 再按 `V` 停止所有用户进程并回机械臂；机械臂 q 值保持正常，证明启动/调度/FPU 状态没有被 `#DE`、`#PF` 或 COW 路径破坏。再按一次 `V` 能重新创建 A/B/C/D/F，ASID 从 8 起、PID 仍复用 4-9，`PHYS PAGES` 保持 `20/255`，COW 统计累计为 `forks 4 shared 16 live 2 breaks 9`，没有 ZOMBIE/PID/页泄漏。
- `V` 页数字 `2` 切到 `page 2/4 TREE`：`roots 5 used 6/12 live 3 zomb 1 dead 2`，`PID 7 userD CH 1 W 1`，其下 `+1 PID 8 PP 7 ST ZOMB`；树按真实 PPID 递归，`W` 是 ZOMBIE 子进程数，不是静态文本。
- `V` 页数字 `3` 切到 `page 3/4 ADDRESS`：`userA CR3 00100000 ASID 1 VMA 6`，6 条 VMA 从 `00400000..00406000`；CODE `R-X PTE R-`、DATA/STACK/HEAP `RW- PTE RW`、GUARD `--- PTE --`、CTRL `R-- PTE R-`。底部 `TEST wait OK cow OK hand OK exec OK pipe OK`，以及 `A brk 00406000 poke 1 peek 48454C50 guard 0 bad FFFFFFFF`。
- `V` 页数字 `4` 切到 `page 4/4 FD/SIG`：fd0 `CONR kind 3`、fd1 `CONW kind 4`、fd2..7 closed，`OPEN fd 2/8`；`EXC #DE cnt 1 pid 8 eip 00400606 sig 8 SIGFPE hdl 1`；`#PF pid 7 eip 004002A4 cr2 00401080 err 00000007 count 8`；`PIPE obj 0`。
- `V` 页 `PgDn` 后窗口变 `3-12/12`，`SLOT 2..11` 全部出现；再 `Up` 两次选中槽 4，详情仍显示 `TASK ZOMB ... AS CR3 0011A000 ASID 5`。空槽详情显示 `SELECTED slot 6 EMPTY; use UP/DOWN to a used PCB slot`，底部仍保留 `POOL/PHYS/SCROLL` 统计。
- P5.2 clean 构建 `kernel.bin=64,872`、`boot.bin=512`、`disk.img=1,474,560` 字节；SHA256 分别为 kernel `48b046eb...`、boot `d9a70ce2...`、disk `97379832...`。增量构建与 `make clean && make all` 的 kernel 哈希一致，证明截图对应的是 clean 产物。
- P5.3 clean 构建 `kernel.bin=64,808`、`boot.bin=512`、`disk.img=1,474,560` 字节；SHA256 分别为 kernel `a39a6bd5...`、boot `d9a70ce2...`、disk `b1490110...`。`__bss_end=0x9395C`，`AEVUM_KERNEL_END=0x94000`；两轮 QEMU 压测截图与文本均来自该 clean 产物。
- 按 `S`（扫描码 `0x1F`）进入 `AEVUM / P5.3 FORK/WAIT STRESS`：第一轮 `round 100/100 first 5 -> 5 live 1 state STRESS OK`，`PHYS 6/255 proc 1/12 AS 1/12 KSTK 1/12`；按 `S` 停止回主画面，再按 `S` 第二轮仍为 `round 100/100`、首末 PID `5 -> 5`、`PHYS 6/255`、`proc/AS/KSTK 1/12`，ASID 从 1 变为 102。两轮都完成 100 次 `wait` 且 PID 复用，证明子进程回收后 PID/AS/内核栈/物理页不泄漏。
- P6.0 clean 构建 `kernel.bin=64,488`、`boot.bin=512`、`disk.img=1,474,560` 字节；SHA256 分别为 kernel `48b25c3f...`、boot `d9a70ce2...`、disk `bbcc9235...`。`__bss_end=0x9387C`，`AEVUM_KERNEL_END=0x94000`。
- P7.0 `spawn` clean 构建与 QEMU 验收：D lane 在四轮 fork/wait 后调用 `eax=18 spawn(1, argv, envp)`，子进程不复制父 AS，独立 AS/PCB/内核栈/用户栈，`exec(1)` 后 `exit(10)`，父 `wait` 得到 10；V 页 TEST 行显示 `spawn OK`。
- P7.1 clean 构建 `kernel.bin=70,568`、`boot.bin=512`、`disk.img=1,474,560` 字节；SHA256 分别为 kernel `0E963C6BB20E9F3E8BA6ADC61BE3C4CB3FC4E685D54C396062D23A14CACF281B`、boot `218ECC892630F5F723B8E3228898714B18D82BF31A4AD31071F9A3480B6CE3D2`、disk `FE69DF086AC6B54D41E5A37E8FE79C98785EF66E994AF26D362B6475BBDF8C2`。`__bss_start=0x913C0`、`__bss_end=0x952BC`，`AEVUM_KERNEL_END=0x96000`；增量构建与 `make clean && make all` 的 kernel 哈希一致。
- P7.1 QEMU 验收：V 页 ADDRESS 显示 `TASK READY ... THR 1 TID 7`、`THREAD tid 6 join 0 shared 1 THRD`；TEST 行 `wait OK cow OK hand OK exec OK pipe OK spawn OK thr OK`。线程组 PID 7，主线程 TID 7，worker TID 6；worker 对共享计数器加 1 后 `thread_exit(0)`，主线程 `thread_join(6, status)` 返回 0、status 0，回收后线程任务槽/内核栈归还，只剩 `THR 1`。
- P7.1 边界：只验证正常 clone/exit/join；尚未覆盖主线程先退、worker 继续、重复 join、join 自己、worker `#PF/#DE`、多线程 `exec` 拒绝返回值和 `process_stop_all()` 的线程组停止语义。`clone` 只接受 `VM/FILES/SIGHAND/THREAD`，没有 `CLONE_FS`、TLS、futex、detach 或 per-thread signal pending。
- P7.2 clean 构建 `kernel.bin=71,272`、`boot.bin=512`、`disk.img=1,474,560` 字节；SHA256 分别为 kernel `0BBD860EEA0A89E2DE00A4431CF56629DAA1426772867216AA03AA98B6C7BF27`、boot `218ECC892630F5F723B8E3228898714B18D82BF31A4AD31071F9A3480B6CE3D2`、disk `43D37B6F70507E30A9A8CA1A1D392D6E86C83AAC1FF734FAA60D0F1716ECA10A`。`__bss_start=0x91680`、`__bss_end=0x955BC`，`AEVUM_KERNEL_END=0x96000`；`.text` 结束 `0x8F78E`，`.rodata` `0x8F7A0..0x91568`，`.data` `0x91580..0x91668`，`kernel.bin` 结束正好 `0x91668`。
- P7.2 QEMU 验收：V 页 ADDRESS 显示 `THREAD tid 6 join 0 shared 1 THRD det OK`；TEST 行 `wait OK cow OK hand OK exec OK pipe OK spawn OK thr OK det OK`；`TASK READY ... THR 1 TID 7`。第二个 worker 从 `eax` 取共享计数器地址，`gettid` 后自 `thread_detach`，返回 0；它写计数器 1、置完成标记后 `thread_exit(0)`。主线程对 detached TID 调 `thread_join` 得到 -1，写 `DETD=0x44544544`；任务槽由 `task_reap_detached()` 延后回收，页面只剩主线程。
- P7.2 边界：detach 只验证 self-detach 的正常退出；最后一个活线程是 detached 线程时的行为、重复 detach、主线程 detach 其他 worker、detached 线程故障终止整组、以及 `process_stop_all()` 对 detached 线程的停止语义仍未单独压测。
- P7.3 clean 构建 `kernel.bin=72,040`、`boot.bin=512`、`disk.img=1,474,560` 字节；SHA256 分别为 kernel `73A439C9626C1EAE65C55732ECFBDF04FE31FEA2EE835C6978DE6660ACBC9D33`、boot `218ECC892630F5F723B8E3228898714B18D82BF31A4AD31071F9A3480B6CE3D2`、disk `BF5E3A8D8A8A3355F0D6A86E45F003328AAF1D5C8F0FA679624FDEFAFBF51C3D`。`__bss_start=0x91980`、`__bss_end=0x9587C`，`AEVUM_KERNEL_END=0x96000`；`text 71,784`、`data 232`、`bss 16,124`。
- P7.3 QEMU 验收：V 页 ADDRESS 显示 `THREAD tid 6 join 0 shared 1 ok THRD det OK main OK arg OK`；TEST 行 `wait OK cow OK hand OK exec OK pipe OK spawn OK thr OK det OK`；`TASK READY ... THR 1 TID 7`。fork 子进程主线程先 `thread_exit(0)`，worker 继续运行、`thread_join` 主 TID 得到 status 0，再以 `exit(7)` 结束；父进程 wait 返回子 PID、status 7，写 `MTHR`。`EDGE` 覆盖 join/detach 的 0、-1、self、99。
- P7.3 边界：尚未覆盖跨线程组 join 一个真实存在的 TID、detach 已 ZOMBIE 线程、主线程 detach 自己后退出、主线程 ZOMBIE 留在组内由最后线程触发整组 `process_reap()`、以及 detached 线程故障终止整组。
- P7.4 clean 构建 `kernel.bin=72,744`、`boot.bin=512`、`disk.img=1,474,560` 字节；SHA256 分别为 kernel `B7473DDC26D05F1F25273B36DFFB13CBD956BFCE4EE77AA4CB96852926C053B4`、boot `218ECC892630F5F723B8E3228898714B18D82BF31A4AD31071F9A3480B6CE3D2`、disk `801EC6310ED509530C3C347A9CF764B096E74B9074F84E06BE006E82D9083DAA`。`__bss_start=0x91C40`、`__bss_end=0x95B3C`，`AEVUM_KERNEL_END=0x96000`；`.text` 64,839、`.rodata` 7,624、`.data` 232、`.bss` 16,124。
- P7.4 QEMU 验收：V 页 ADDRESS 显示 `THREAD tid 6 join 0 shared 1 ok THRD det OK main OK arg OK grp OK`；TEST 行 `wait OK cow OK hand OK exec OK pipe OK spawn OK thr OK det OK`；`TASK READY ... THR 1 TID 7`。子进程主线程创建 A/B 两个 worker 后不 join、以 ZOMBIE 留在组内；A 退出 5，B join A 得到 status 5 后作为最后线程退出 7，父 `wait` 得到 7，`process_reap()` 释放整组，tasks 表中该子进程 3 个任务槽全部消失。
- P7.4 边界：未覆盖 worker B 不 join A、A 退出后以 ZOMBIE 留到整组回收的子变体；未覆盖 detached worker 故障终止整组、主线程 ZOMBIE 被单独 detach；多线程 `exec` 仍拒绝。`wait` / `thread_join` 的阻塞语义由 P7.5 接续。
- P7.5 clean 构建 `kernel.bin=73,992`、`boot.bin=512`、`disk.img=1,474,560` 字节；SHA256 分别为 kernel `d4517d1595d6250126f69c39d6170c3b65f371bae0ef8480ab2eb49867cd6d95`、boot `218ecc892630f5f723b8e3228898714b18d82bf31a4ad31071f9a3480b6ce3d2`、disk `e99cb5b6f7eb2ae478864ea0622fd6493daef793d3794a8ef7a4be436dca5c2e`。`__bss_start=0x92120`、`__bss_end=0x9601C`，`AEVUM_KERNEL_END=0x97000`；`.text` 66,063、`.rodata` 7,656、`.data` 232、`.bss` 16,124；`kernel.bin` 结束于 `0x92108`。ring3 用户程序 `0x80110..0x810EF` 共 4,063B，低于 4KB code VMA。
- P7.5 QEMU 验收：V 页 ADDRESS 第 15 行 `EXEC ... THR 1 TID 7 blk 7 /1`；第 21 行 `TEST wait OK cow OK hand OK exec OK pipe OK spawn OK thr OK det OK blk OK`；`THREAD tid 6 join 0 shared 1 ok THRD det OK main OK arg OK grp OK`。父 `wait` 在子 LIVE 时阻塞，子主线程 `thread_join` 在 worker LIVE 时阻塞；worker 退出 4、子写 `BLK5` 后退出 9，父被唤醒得到 status 9 并写 `WBLK`。tasks 表只剩 control/render/idle/userA/userB/userD 六个任务槽，P7.5 子进程主线程与 worker 均已回收；P7.4 的 `grp OK` 路径仍通过。
- P7.5 边界：已覆盖单父、单子、单 worker 的正向阻塞/唤醒；未覆盖 `wait`/`join` 超时、信号 EINTR、多个等待者同时等同一目标、TID/PID 复用竞态。第一版把“重查 + 置 BLOCKED”放在同一 `cli` 窗口，唤醒只在任务真实 ZOMBIE 后发生，以此作为 lost wake 的唯一防线。超时由 P11.1 补上，EINTR 由 P11.7 补上。
- P8 clean 构建 `kernel.bin=75,336`、`boot.bin=512`、`disk.img=1,474,560` 字节；SHA256 分别为 kernel `5198943bab94bbf3aa630b67285a33fd00851dfa761ea39392abc3439b039c8d`、boot `218ecc892630f5f723b8e3228898714b18d82bf31a4ad31071f9a3480b6ce3d2`、disk `7ea3bdcb7e1e8eca63814ab88cd35b0f2bf698afcef74faeb47b127b1aea56e6`。`__bss_start=0x92660`、`__bss_end=0x9669C`，`AEVUM_KERNEL_END=0x97000`；`.text` 67,420、`.rodata` 7,656、`.data` 232、`.bss` 16,444；`kernel.bin` 结束于 `0x92648`。ring3 用户程序仍为 `0x80110..0x810EF` 共 4,063B，无 code VMA 变化。
- P8 QEMU 验收：机械臂主页面右下显示 `kthr 4 s5 OK`，`TASK SCHED P3/31`；`kping` 运行时 TID 4，退出码 5，join 前 control 在 `task_block_until()` 进入 BLOCKED。tasks 数组 dump 只剩 control/render/idle 三个槽，slot 3 全零，TID 4 已归还；kthread 计数 `created=1 exited=1 reaped=1 join_blocks=1 join_wakes=1 failed=0`，动态栈使用量在创建前/join 后都为 0。
- P8 边界：只做单创建者、单 joiner、无 detach 的最小闭环。未 join 的 kthread ZOMBIE 泄漏由 P9 补上；多个 joiner 等同一 TID、join 超时/取消、TID 复用竞态、kthread 故障终止、worker 池和高频创建/销毁压测仍未覆盖。`kthread_create` 只允许 ring0 任务调用；kthread 不创建 PCB，也不进入用户线程组。
- P9 clean 构建 `kernel.bin=77,160`、`boot.bin=512`、`disk.img=1,474,560` 字节；SHA256 分别为 kernel `e929264092c1725186393e67a1b3b32e4d537455d53c1aa50f0d1265f4a6ef8d`、boot `218ecc892630f5f723b8e3228898714b18d82bf31a4ad31071f9a3480b6ce3d2`、disk `8744b4b8b133e10296a225cab802a5725769973acc053b512bf42f08d5c71f5a`。`__bss_start=0x92D80`、`__bss_end=0x96DFC`，`AEVUM_KERNEL_END=0x97000`；`.text` 69,210、`.rodata` 7,700、`.data` 232、`.bss` 16,508；`kernel.bin` 结束于 `0x92D68`。ring3 用户程序仍为 `0x80110..0x810EF` 共 4,063B。
- P9 QEMU 验收：clean 构建后 `timeout` 启动 QEMU，串口首帧仍为 `a5 5a 01`，主页面右下 `kt 4 s5 a1 OK`，`TASK SCHED P3/31`。`s5` 是 `kping` 正常 join 的退出码，`a1` 是 `korph` 的自动回收次数；页面 `OK` 来自 `kthread_demo_ok`，它同时要求 `reaped==2`、`auto_reaped==1`、`live==0`、`join_blocks>0`，且 `kernel_stack_used()` 回到创建前。
- P9 边界：grace 是 100 tick 固定值，晚于 grace 才 join 的调用者得到 -1；这次只验证单创建者、无 joiner 的自动回收，没有覆盖多个 joiner、join 超时/取消、TID 复用竞态、kthread 故障终止和高频创建/销毁。自动回收在调度器切换路径上扫 16 个任务槽，未做单独延迟测量；BSS 距 `AEVUM_KERNEL_END` 只剩 516B，继续加字段前必须先算预算。
- G 页按 `G` 进入后约 3 秒抓屏，`LAST REPARENT` 显示 `parent 4 / exited / children 2 / famA ->3 / famB ->3 / reaper 3`；树中 `famA`/`famB` 已挂到 `idle` 下面，说明 4 行显示与 reaper 下移没有破坏现有两子进程场景。
- V 页 `2 TREE` 抓屏显示 `roots 5 used 6/12 live 3 zomb 1 dead 2`，底部 `ORPHAN none yet` 不覆盖 TREE 统计和第 23/24 行公共底栏；当前 demo 没有父进程先退出留子的 lane，所以只验证了空事件布局，事件写入路径由 `process_exit_current/process_terminate_current` 的真实退出分支调用。


- 在机械臂主画面按 `K`（扫描码 `0x25`）：页面切到 `AEVUM / KERNEL PAGE FAULT`，显示 `task 2 render`、`CS=0x0008 / CPL 0`、`EIP=0x000837C1`、`CR2=0x00400000`、`ERR=0x00000002`、`CR3=0x00010000`、`P=0 W/R=1 U/S=0 RSVD=0 I/D=0`、`fault count 1`、`recoveries 0` 和 `kernel image 0x00080000..0x0008F400`；按 `R` 后回到机械臂，q 值继续变化。先跑完整 V 后按 `K`，累计 `fault count 6`：V 页自身 3 次、V 停止路径额外 2 次、K 探针 1 次；这个 count 不是单次 probe 次数。按 `H` 才停机。
- P11.1 的任务状态：`TASK_BLOCKED` 增加可选 `wake_tick`；0 表示普通无限阻塞，非 0 表示绝对 PIT deadline。正常唤醒必须清 `wake_tick`，否则残留 deadline 会把下一次普通阻塞提前唤醒。
- P11.1 的超时窗口：`task_block_until_timeout()` 在进入时固定 deadline，循环内先 `ready(ctx)` 再比较 `(int)(tick_total-deadline)>=0`；只有两者都不满足才写 `TASK_BLOCKED + wake_tick` 并 `int $0x40`。虚假唤醒会回到循环，deadline 不变；条件与超时同 tick 时条件先返回。
- P11.1 的 IRQ0 扫描：`task_schedule_irq()` 先 `tick_total++`，再 `task_wake_expired(tick_total)`，最后做 `prev->cpu_ticks/vruntime` 和 `task_pick_next()`。到期任务从 BLOCKED 改 READY 并清 `wake_tick`；如果当前任务就是到期任务且没有其他 READY，调度器会选回自己，返回后由 `task_block_until_timeout()` 返回 1。
- P11.1 的用户 ABI：`eax=24 sleep(ebx=ticks)` 只看 `ebx`，`ticks=0` 直接返回 0；`eax=25 wait_timeout(ebx=pid,ecx=user_status,edx=ticks)` 先按现有 `process_wait_common()` 扫描 ZOMBIE，没有目标时进入超时阻塞。成功返回子 PID，超时返回 0，参数/状态失败返回 -1；`ticks=0` 只查询一次，不进入 BLOCKED。
- P11.1 的等待统计：`sleep_block_total/sleep_wake_total/timeout_wake_total` 由 `task_timer_stats()` 导出；D lane 慢子 `sleep(20)`、快子 `sleep(1)`，父 `wait_timeout(5)` 超时一次，C 页实测 `b 2 w 2 tmo 3`。
- P11.1 clean 构建 `kernel.bin=78,536`、`boot.bin=512`、`disk.img=1,474,560`；SHA256 分别为 kernel `c3bba402e4b841dd644771f8c87a76c098626b3ee4a80a14eb7f4f994f0368ce`、boot `218ecc892630f5f723b8e3228898714b18d82bf31a4ad31071f9a3480b6ce3d2`、disk `fd47d2ae00438bb2e5dea5f4e3ce221685ca00d784716af2e2ca219c7bcc9998`。`__bss_start=0x932E0`、`__bss_end=0x972DC`，`AEVUM_KERNEL_END=0x98000`；`.text=0x113A0`、`.rodata=0x1E38`、`.data=0xE8`、`.bss=0x3FFC`；`sizeof(struct task_struct)=108B`，16 槽共 1,728B。
- P11.1 QEMU 验收：V 页 ADDRESS 选中 PID 7 显示 `tmr OK`、`CHILDREN live 0 zomb 0`、`blk 6 /1`；C 页显示 `SLEEP b 2 w 2 tmo 3`；P5.3 复测 `round 100/100 first 5 -> 5 live 1 state STRESS OK`、`PHYS 6/255`、`proc/AS/KSTK 1/12`；主页面右下 `kt 4 s5 a1 OK`；串口无 fault/panic。
- P11.1 边界：超时是 PIT tick 粒度（100Hz=10ms），不是高精度定时器；`wait_timeout` 不是完整 `WNOHANG` 语义，`ticks=0` 只是“查询一次后返回 0”；`sleep` 不可被信号提前打断，超时也不会自动杀子进程；多等待者、EINTR 和 `wait` 超时后的 PID 复用竞态仍未覆盖。
- P11.2 的优先级读写：`task_priority_get(tid)` 返回 0..3 或 -1；`task_priority_set(tid,priority)` 校验 0..3，在 `cli` 窗口内只改 `priority`，不重算历史 `vruntime`。`tid=0` 表示 current；ZOMBIE 不接受 set；用户态只能操作 `user` 任务，不能改 control/render/idle。
- P11.2 的继承：`task_fork_user()` 使用父任务 `current_task->priority`；`task_create_thread_user()` 使用当前线程优先级；`process_clone_thread_current()` 删除原先被忽略的 `priority` 参数，避免 clone 继续硬编码 1。
- P11.2 的用户 ABI：`eax=26 getpriority(ebx=tid)`、`eax=27 setpriority(ebx=tid,ecx=priority)`；返回值分别是 0..3/-1 与 0/-1。`tid` 是任务 TID，不是进程组 ID。
- P11.2 D lane 验收：timer 轮读默认 1、set 3、读回 3、set 4 返回 -1、set 1 内核任务返回 -1；fork 慢子后 `getpriority(child)==3`，父恢复 1；P7.1 clone 前父线程设 2，clone 后 `getpriority(TID)==2`，join 后恢复 1。全部通过写 `0x401260="PRI1"`，V 页 ADDRESS `TASK READY P1` 与 `pri OK`。
- P11.2 clean 构建 `kernel.bin=79,016`、`boot.bin=512`、`disk.img=1,474,560`；SHA256 分别为 kernel `39e8479b60d2de6d6a31681ecfd76f61c9a54122dd5c548dadc359fd7f874ae3`、boot `218ecc892630f5f723b8e3228898714b18d82bf31a4ad31071f9a3480b6ce3d2`、disk `8e716d09fb466cb93bdf7c42fa669b4e2005bb4cf3a176a28ee2c482282c62b3`。`__bss_start=0x934C0`、`__bss_end=0x974BC`，`AEVUM_KERNEL_END=0x98000`；`.text=0x11568`、`.rodata=0x1E3C`、`.data=0xE8`、`.bss=0x3FFC`；`sizeof(struct task_struct)=108B` 不变。
- P11.2 QEMU 验收：V 页 ADDRESS 选中 PID 7 显示 `TASK READY P1`、`tmr OK pri OK`、`CHILDREN live 0 zomb 0`；P5.3 复测 `round 100/100 first 5 -> 5 live 1 state STRESS OK`、`PHYS 6/255`、`proc/AS/KSTK 1/12`；主页面右下 `kt 4 s5 a1 OK`；串口无 fault/panic。
- P11.2 边界：没有权限组/进程组语义，用户可改任意 user 任务；没有 nice、PI/futex、优先级上限继承；setpriority 不触发立即抢占，只影响下一次 PIT 选择。ring3 仍受 4KB code VMA 限制，本轮把 `code_size` 压到 4,091B，余量 5B。

## P11.3 对象等待队列与阻塞 I/O

P11.3 保留 `eax=15 read` / `eax=16 write` 的非阻塞语义，新增独立阻塞 ABI，避免改变 P4.3 pipe、P4.4 console 和 ring3 既有 lane 的返回约定。

- 等待队列：`include/kernel/task.h` 新增 `struct wait_queue { u8 wake_seq; }`、`wait_queue_init()`、`wait_queue_wake_all()`、`task_block_on()`、`task_io_stats()`；`task_struct` 增加 `waitq`，`sizeof=112B`。`task_block_on(q,ready,ctx,ticks)` 在 `cli` 窗口内先重查条件、再查 deadline，才置 BLOCKED + `wake_tick` + `waitq`；`wait_queue_wake_all` 扫 16 槽把 `waitq==q` 的 BLOCKED 任务改 READY，只改状态不切任务。所有普通唤醒/超时/清零路径都清 `waitq`。
- pipe：`kernel/ipc/pipe/pipe.c` 的 `struct pipe` 增加 `read_wq/write_wq`；`pipe_read_block()` 在空且写端活着时等，EOF 立即 0；`pipe_write_block()` 在容量不足且读者存在时等，`readers==0` 立即 -1；读写成功分别广播 writer/reader，`pipe_release()` 在端点关闭/最后引用释放时广播。
- console：`drivers/console/console.c` 增加静态 `input_wq`；`console_input_push()` 广播，`console_read_block()` 等输入，超时 -2；输出路径不阻塞。
- fd/ABI：`kernel/proc/fd/fd.c` 增加 `proc_fd_read_block()` / `proc_fd_write_block()`，先校验 fd kind、用户范围、长度，再 `copyin/copyout`；`syscall.c` 增加 `eax=28 read_block(ebx=fd, ecx=buf, edx=len, esi=ticks)` 与 `eax=29 write_block`。成功字节数、EOF 0、错误 -1、超时 -2；`ticks=0` 等价非阻塞。
- image 3：新增 `user/exec-io/exec_io.asm`，固定 `0x400000`，`user_io_exec_start/end`，最终 644B；`process.c` 增加 image 3 分支，D lane 用 `spawn(image_id=3,argv=0,envp=0)` 启动并 wait 退出码。镜像三段验收：空 pipe `read_block(...,2)` 超时 -2；fork 子 `sleep(20)` 写 `IORD`、父 `read_block(...,500)` 读 4B；fork 后父保留读端填满 64B、`write_block(...,1,500)` 返回 1，子 `sleep(100)` 后读 1B。payload 全在 data 页，不能从只读 code VMA copyin。
- Makefile：新增 `build/user/exec_io.o` 与 `user/exec-io/exec_io.asm` 规则。
- clean 构建：`kernel.bin=81,768B`、`boot.bin=512B`、`disk.img=1,474,560B`；`__bss_start=0x93F80`、`__bss_end=0x97FDC`，余量 36B；`.text=73,769B`、`.rodata=7,744B`、`.data=232B`、`.bss=16,476B`。SHA256 kernel `940151ec21468b1a5eaf063c8c5e7f5b8bb9c98339b56adecba470cff60070dc`、boot `218ecc892630f5f723b8e3228898714b18d82bf31a4ad31071f9a3480b6ce3d2`、disk `5c435358e58f9008b0599935dd6529abc05a47b5b173665f72442c1e21cf8c55`。
- ring3：P11.3 lane 后 `code_size=4,061B`（`user_program_end=0xFDD`），4KB 余量 35B；用零初始化复用、`inc dword [flag]`、`.child_main_exit` 压缩把一度 4,169B 的镜像拉回上限内。
- QEMU 验收：V 页 ADDRESS PID 7 `io OK`、`REAP1 6 img3 a0 e0`、`CHILDREN live 0 zomb 0`；C 页 `IO b 3 w 2 tmo 1`、`SLEEP b 4 w 4 tmo 6`；P5.3 `round 100/100 first 5 -> 5 live 1 state STRESS OK`、`PHYS 6/255`、`proc/AS/KSTK 1/12`；主页面 `kt 4 s5 a1`；串口无 fault/panic。
- 边界：等待队列是广播，不是 FIFO/优先级队列；`ticks` 为 PIT tick 粒度；没有 poll/select、EINTR、非阻塞标志位、部分写保证；console 输出没有背压；image3 的等待超时会计入 P11.1 全局 `timeout_wake_total`，C 页 `SLEEP tmo` 会包含它。

## P11.4 idle 停机与空闲调度

P11.4 把 idle 从“普通 READY 任务”改成真正的空闲任务。P11.3 的加权公平选择会给 idle 约 12% 的 tick；P11.4 改为只在没有非 idle READY 时选中它，让 CPU 进入 `sti; hlt`，而不是在 idle 循环里空转。

- `include/kernel/task.h` 增加 `task_set_idle_task()`、`task_note_idle_hlt()`、`task_idle_hlt_total()`；`kernel/task/task.c` 增加静态 `idle_task` 与 `idle_hlt_total`。`arm_app_init()` 在 `task_create(0,"idle",proc_idle,AEVUM_STACK_IDLE,&p_idle)` 后调用 `task_set_idle_task(p_idle)`，登记唯一 idle。
- `task_pick_next()` 同时收集非 idle `best` 与 `idle_best`。存在任意非 idle READY 时返回 `best`；只有非 idle READY 为空时才返回 `idle_best`。选择仍按 `vruntime` 最小、同值按 `prev` 之后轮转；idle 不再参与这套比较。
- `proc_idle()` 被选中后执行 `task_note_idle_hlt(); __asm__("sti; hlt")`；`sti` 保证 PIT 可再次抢占，`hlt` 在 halt 状态等待中断。B 键（扫描码 `0x30`）的 `idle_block_req/task_block()` 调试路径保留；因为 P11.4 后 idle 平时不会被选中，B 键会调用 `task_force_idle_demo()` 强制选中 idle 一次，确保 `task_block()` 真正执行。I 键探针不复用它。
- I 键（扫描码 `0x17`）在无 demo、idle 未 block、phase=0 时设置 `idle_probe_until=tick_total+40`、`idle_probe_phase=1`；control 与 render 在循环顶部检测 phase=1 后调用 `task_block()`。idle 在到期后 `task_wake(control)`、`task_wake(render)`、清 phase、`task_yield()`，把执行权交回非 idle READY。
- C 页 `app/arm/render/render.c` 增加 `IDLE hlt`：第 21 行 x=26 标签、x=35 计数，非零绿色；计数来自 `task_idle_hlt_total()`，不是渲染层估算。
- 构建：新增代码第一次 clean build 把 BSS 推到 `0x981FC`，越过旧 `0x98000` 0x1FC。按既有预算约定扩 boot 窗口：`boot.asm` 192→208 扇区（第二段 64→80），`kernel.ld` 与 `config/memory.h` 同步到 `0x9A000`。
- P11.4 clean 构建 `kernel.bin=82,312B`、`boot.bin=512B`、`disk.img=1,474,560B`；`.text=74,225B`、`.rodata=7,824B`、`.data=232B`、`.bss=16,476B`；`__bss_start=0x941A0`、`__bss_end=0x981FC`，BSS 余量 3,588B，镜像余量 24,184B；`sizeof(struct task_struct)=112B` 不变。SHA256 kernel `c1070904c321928d69f709b73746cd88a72a9bffb9cb233271e71662dda37a98`、boot `c41c5f5d350976a553acc1da6992175c53b2e00885f088e9a649675143800bb7`、disk `0cc40a815f3710cea1ba7991e3852bb7e63dc0e1246a93ebd6bce88a295e70c9`。
- QEMU 基线：PIT 3,113 tick 时 idle `TICKS 0`、`CPU% 0`、`IDLE hlt 0`，主页面 `kt 4 s5 a1 OK`。I 键探针后 C 页 `IDLE hlt 39`、idle `TICKS 39`、PIT 4,516；探针结束后继续到 PIT 8,043，`IDLE hlt` 仍为 39，control/render 的 TICKS 继续增长。P5.3 `round 100/100 ... STRESS OK`、`PHYS 6/255`、`proc/AS/KSTK 1/12`；串口无 fault/panic。
- 边界：只做单核、100Hz PIT、静态任务表的 idle；没有 SMP/APIC、tickless、idle governor、C-state、唤醒源统计。I 键探针靠 control/render 主动 block 制造“无非 idle READY”窗口，不是自然负载空闲检测；`IDLE hlt` 只统计 hlt 次数，不统计停留时间或被哪个中断唤醒。

## P11.5 显式时间片与 PIT 延迟重调度

P11.5 把“每个 PIT tick 都重选任务”收成真正的显式片：片没用完时 IRQ0 只记账并返回当前帧，片归零才进入 `task_pick_next()`。

- `include/kernel/task.h` 增加 `TASK_SLICE_TICKS=4u`（100Hz=40ms）与 `task_slice_stats(u32 *quantum,u32 *expires,u32 *defers)`。
- `kernel/task/task.c` 的 `task_struct` 在 `waitq` 后增加 `u32 slice_left`；`task_zero()` 清 0，`task_boot()` 与 `task_create_common()` 初始化为 4，`task_pick_next()` 返回 `best/idle_best` 前重置为 4。
- IRQ0 仍执行 `interrupt_eoi()`、`tick_total++`、`task_wake_expired()`、`cpu_ticks++`、`vruntime += 64/weight`；随后 `slice_left--`。若仍大于 0，`tick_defer_total++` 并 `return (u32)frame`，跳过 `task_pick_next()/switch_trace/current_task` 更新；若到 0，`slice_expire_total++` 才重选。
- 提前返回在 `prev->ctx.esp=(u32)frame` 之后，当前任务的内核栈帧保持可恢复；`sched_reason` 保留上次值，下一 tick 重新写 `SCHED_TICK`。
- `task_yield()` 视为放弃剩余片；下一次 `task_pick_next()` 给被选中任务重置整片。因此协作式 control/render 正常负载下 `EXP` 为 0，片到期证据由 CPU-bound duel 与 idle 探针提供。
- C 页 `app/arm/render/render.c` 第 19 行 x=52 `QUANTUM 4t`、x=64 `EXP <count>`，第 24 行说明；`EXP` 与 `PREEMPTIONS` 分开记账。
- P11.5 clean 构建 `kernel.bin=82,664B`、`boot.bin=512B`、`disk.img=1,474,560B`；`.text=74,528B`、`.rodata=7,888B`、`.data=232B`、`.bss=16,540B`；`__bss_start=0x94300`、`__bss_end=0x9839C`，BSS 余量 7,268B，镜像余量 23,832B；`sizeof(struct task_struct)=116B`，`tasks[]=16×116B`。SHA256 kernel `d6d261d535583ec8669d6f85449eb7b850f392accf3df2139d7e8f39d34f3804`、boot `c41c5f5d350976a553acc1da6992175c53b2e00885f088e9a649675143800bb7`、disk `8d42c7a376647258cdf86298fd7a5e61bb74101c9d92b7e2b824d8dc4109f627`。同时把 `Makefile` 体积守卫从 98,304/192 扇区修正为 106,496/208 扇区，与 P11.4 的 boot 窗口一致。
- QEMU：普通负载 PIT 1,897 tick 时 `QUANTUM 4t / PREEMPTIONS 0 / EXP 0 / SWITCHES 5,725`，control/render 57/43、idle 0%（协作 yield 重置片，EXP 为 0 是预期）；T duel 显示 `PIT PREEMPTIONS 20`，磁带交替；停 duel 后 PIT 4,827 时 `PREEMPTIONS 100 / EXP 100 / SWITCHES 16,040`；I 键探针后 `IDLE hlt 39`、idle `TICKS 39`、PIT 11,676、`PREEMPTIONS 100 / EXP 109`，多出的 9 次是 idle 片到期后仍选回 idle。P5.3 `round 100/100 ... STRESS OK`、`PHYS 6/255`；主页面 `kt 4 s5 a1 OK`；串口无 fault/panic。
- 边界：片固定 4 tick，不按优先级缩放；没有动态片、O(1) runqueue、SMP、per-CPU、实时类、调度延迟统计；等待队列仍广播非 FIFO、无 EINTR，这些不在 P11.5 范围（P11.6 已补 FIFO，P11.7 已补 EINTR）。

## P11.6 等待队列 ticket FIFO 与定向唤醒

P11.6 不引入 per-object 链表，只在每个等待队列上放一个单调票据分配器：队列仍扫描全局 16 个任务槽，但“谁先被唤醒”由 `wait_ticket` 决定。

- `include/kernel/task.h`：`struct wait_queue` 从 `{ u8 wake_seq; }` 改为 `{ u32 next_ticket; u32 wakes; }`；新增 `wait_queue_wake_one(struct wait_queue *)` 与 `task_wq_stats(u32 *blocks,u32 *wake_one,u32 *wake_all,u32 *max_depth)`。
- `kernel/task/task.c`：`struct task_struct` 在 `waitq` 后增加 `u32 wait_ticket`；新增 `wq_wake_one_total`、`wq_wake_all_total`、`wq_max_depth`；新增 `wait_queue_depth()` 与 `wait_ticket_alloc()`。`wait_queue_init()` 把 `next_ticket` 初始化为 1。
- `wait_queue_wake_one(wq)`：`pushf; cli` 后扫 16 槽，只在 `waitq==wq` 且 `state==TASK_BLOCKED` 的成员里选 `wait_ticket` 最小者；票据比较用 `(int)(a-b)`，允许 u32 回绕。命中后置 READY、`prev->wake_tick=0`、`wq->wakes++`、`wq_wake_one_total++`，不清 `wait_ticket`。
- `task_block_on(q,ready,ctx,ticks)`：首次入队时 `wait_ticket=wait_ticket_alloc(q)`，并更新 `wq_max_depth`；被定向唤醒后重查条件仍失败、再次阻塞时沿用原票据；只有条件满足、超时、调度失败、任务退出或 `wake_all` 才清 `waitq/wait_ticket`。`task_wake_expired()`、`task_wake()`、`task_terminate_threads()`、`task_wake_process()`、`task_set_current_state()` 都同步清理。
- `wait_queue_wake_all(wq)`：仍扫 16 槽广播，只在真正把 BLOCKED 成员改 READY 时累加 `wq_wake_all_total`，并清掉这些成员的票据。
- `kernel/ipc/pipe/pipe.c`：`pipe_read()` 消费后 `wake_one(write_wq)`，若仍有数据再 `wake_one(read_wq)`；`pipe_write()` 写入后只 `wake_one(read_wq)`；`pipe_release()` 的关闭/EOF 路径继续 `wake_all`。
- `drivers/console/console.c`：`console_input_push()` 只 `wake_one(input_wq)`；`console_read()` 取走字符后若仍有积压，再 `wake_one(input_wq)`。
- `app/arm/render/render.c`：C 页第 23 行 `WQ blk <n> one <n> all <n> dep <n>`，第 24 行改为 `QUANTUM/EXP = slice; WQ one=directed, all=broadcast; CPU%=ticks/total`；`blocks` 复用 `io_block_total`。
- `user/exec-io/exec_io.asm`：不新增 image 4，直接在 P11.3 image 3 上加三段 FIFO 等待。data pipe `0x401100`、result pipe `0x401108`、子 PID `0x401110/114/118`、延迟 `0x40111C`、id `0x401120`、ready `0x401124`、order `0x401128`、counter `0x40112C`、token `0x401130`、child buf `0x401134`、status `0x401138`。父 fork 三个子（延迟 20/40/60，id `1/2/3`），关闭 data 读端/result 写端；子关闭继承的 data 写端/result 读端，sleep 后向 result 写 `R`，再 `read_block(data,500)`，读 token 后回写 id。父收三个 `R`，sleep 30，再每隔 50 tick 写 A/B/C，读回 id 必须为 `1/2/3`，wait 三个子状态必须为 0。失败码 13..19；成功先写 `P11.3 IO OK\n`、`P11.6 WQ OK\n`，再写 `0x401040="IO13"` 并 `exit(0)`。D lane 不改，仍检查 image 3 退出码并写 `0x4012A0="IOB1"`。
- clean build：`kernel.bin=84,264B`（+1,600B）；`.text=84,022B` 为 `size` 的 text 列（含只读段）、`.data=232B`、`.bss=16,700B`（+160B）；`__bss_start=0x94940`、`__bss_end=0x98A7C`，BSS 余量 5,508B，镜像余量 22,232B；`sizeof(struct task_struct)=120B`、`sizeof(struct wait_queue)=8B`。SHA256 kernel `c9a053b9f04d30f4e4e34fa1305fdfe7ed62a60a507849708847b34d429219e1`、boot `c41c5f5d350976a553acc1da6992175c53b2e00885f088e9a649675143800bb7`、disk `e2a8c563fada0577ae08e43c767681a2405a386e179d643a92eb2512a1a78d2c`。
- QEMU：主页面 `kt 4 s5 a1 OK`；P5.3 `round 100/100 ... STRESS OK`、`PHYS 6/255`；V/ADDRESS PID7 userD `REAP1 6 img 3 a0 e0`、`io OK`；C 页 PIT 11,473 tick，`SLEEP b 11 w 11 tmo 13`、`IO b 9 w 8 tmo 1`、`WQ blk 9 one 8 all 0 dep 3`、`PREEMPTIONS 0 / EXP 0`；再按 `P` 触发 probe 后 PIT 14,948 tick，`PREEMPTIONS 23 / EXP 23`。
- 边界：FIFO 只覆盖已经 BLOCKED 的等待者，新到者可以插队；没有 per-object 链表、优先级等待队列、等待延迟统计、EINTR、poll/select、SMP；`wake_all` 只用于关闭/EOF。

## P11.7 可中断阻塞（EINTR）

P11.7 不引入新字段，只在已有的阻塞 helper 上增加“条件不满足时检查 pending signal”的第三出口。内部返回码 2 表示 EINTR，外部统一映射 -3。

- `include/kernel/proc.h`：新增 `int process_signal_take_current(void)`；`process_wait_timeout()` 与 `process_thread_join_current()` 的注释补 -3。
- `kernel/proc/process.c`：`process_signal_take_current()` 按 1..31 扫描当前进程 `pending`，取走最低位并清 bit，返回信号号；0 表示无 pending。`process_wait_common()` 的 timed/untimed 分支和 `process_thread_join_current()` 在 `block_rc==2` 时返回 -3。
- `kernel/task/task.c`：新增 `eintr_total`、`task_block_signal()` 和 `task_eintr_total()`。三个 block helper 在条件与 deadline 检查之后、置 BLOCKED 之前调用 `task_block_signal()`；命中时清 `wake_tick/waitq/wait_ticket`，恢复 flags，返回 2。`task_sleep_ticks()` 把 2 映射 -3。
- `include/kernel/task.h`：`task_block_until`、`task_block_until_timeout`、`task_block_on` 的返回码注释增加 2=EINTR；`task_sleep_ticks` 注释增加 -3；声明 `task_eintr_total()`。
- `kernel/ipc/pipe/pipe.c`、`drivers/console/console.c`：`pipe_read_block()`、`pipe_write_block()`、`console_read_block()` 在 `task_block_on()` 返回 2 时返回 -3，其余 -2/-1/字节数语义不变。
- `arch/x86/cpu/syscall/syscall.c`：case 22 改成先取 `process_thread_join_current()` 返回值，`rc==-3` 原样写回 `eax`；case 4/24/25/28/29 继续直接透传 int。
- `app/arm/render/render.c`：C 页第 22 行 `priority 0..3 -> weight 8..1; EINTR <n>`，第 39 列显示 `task_eintr_total()`。
- 语义顺序：条件满足 > deadline 到达 > pending signal。`ticks=0` 的非阻塞查询不检查 pending。
- `user/exec-io/exec_io.asm`：在 P11.3/P11.6 image 3 上追加五段 EINTR。数据区 `0x401140/148` 两个 pipe、`0x401150/154` 子 PID、`0x401158` status、`0x40115C` TID、线程栈顶 `0x401F00`。测试 1 用子进程 sleep 20 打断父 `sleep(200)`；测试 2 用保留写端的空 pipe 打断 `read_block`；测试 3 用保留读端的满 pipe 打断 `write_block`；测试 4 用次子 B 退出打断 `wait_timeout(A,200)`；测试 5 用子进程 C 退出打断 `thread_join(worker)`，worker 以纯用户态计数循环保持 RUNNING/READY，避免它自己消费 SIGCHLD。失败码 20..25，成功输出 `P11.7 EINTR OK\n` 后写 `IO13`/exit(0)。
- clean build：`kernel.bin=85,640B`（+1,376B）；`size` text 85,369B、`.data=232B`、`.bss=16,700B`；`__bss_start=0x94EA0`、`__bss_end=0x98FDC`，BSS 余量 4,132B，镜像余量 20,856B；`sizeof(struct task_struct)=120B`、`sizeof(struct wait_queue)=8B`；image 3 `0x81380..0x81D0F`，2,447B。SHA256 kernel `d21a23dd6d28f580793ad0b23bff112381f60749d4e0a4d4ebf90910a95db1ee`、boot `c41c5f5d350976a553acc1da6992175c53b2e00885f088e9a649675143800bb7`、disk `03f1fd15d5f0dff0a14a84caf4708b95930a13bad61373bbb06327a1bce382f1`。
- QEMU：主页面 `kt 4 s5 a1 OK`、control/render 57/43、idle 0%；P5.3 `round 100/100 ... STRESS OK`、`PHYS 6/255`；V/ADDRESS PID7 `REAP1 6 img 3 a0 e0`、`SIG pending 00000000 last 17 count 11 child 11`；C 页 PIT 7,222、`EINTR 7`、`SLEEP b 18 w 14 tmo 16`、`IO b 11 w 8 tmo 1`、`WQ blk 11 one 8 all 0 dep 3`、`PREEMPTIONS 0 / EXP 0`、`IDLE hlt 0`。
- 边界：不新增 `kill()`、信号排队、异步用户 handler、`SA_RESTART`、信号 mask 或 per-thread pending；pending 是进程级的，任何线程在可中断阻塞点都可能消费同一个 pending 位；只验收 SIGCHLD，不跨到 P12 文件系统/网络。

## P11.8 kill 与异步信号投递

P11.8 在 P11.7 的 pending 位上补 `kill()`、返回用户态前的异步 handler 投递和最小 `SA_RESTART`。旧 `eax=11 sigaction` 与 15/16/28/29 的阻塞 I/O 返回值不变。

- `include/kernel/proc.h`：新增 `PROC_SIGINT=2`、`PROC_SIGKILL=9`、`PROC_SIGTERM=15`、`PROC_SIGSTOP=19`、`PROC_SA_RESTART=0x10000000`；声明 `process_sigaction_flags_current()`、`process_signal_send()`、`process_signal_peek_current()`、`process_signal_deliver_async()`、`process_signal_restart_prepare()`。
- `kernel/proc/process.c`：`process_signal_send()` 只允许 self 或直接子进程，`sig=0` 只检查存在，拒绝 SIGSTOP，目标 LIVE 时置 pending 并 `task_wake_process()`；`process_signal_take_current()` 现在跳过 `sig_mask` 并写 `last_sig`；`process_signal_deliver_async()` 按 IGN/DFL/handler 处理，一次一个；`process_signal_restart_prepare()` 只在用户 handler + `SA_RESTART` + `eip-2` 是 `CD 80` 时回退 `eip/eax`。
- `kernel/task/task.c`：`task_block_signal()` 从 take 改为 peek，阻塞点只决定“返回 -3”，不再消费 pending。
- `arch/x86/cpu/syscall/syscall.c`：新增 case 30 `kill`、case 31 `sigaction_flags`；`syscall_dispatch()` 进入时保存原 `nr`，返回 -3 时调用 `process_signal_restart_prepare()`。
- `loader.asm`：`int80_stub` 和 `task_common` 在恢复 ring3 上下文前调用 `process_signal_deliver_async(frame)`；调用后用栈上保存的帧指针恢复 `esp`，避免把函数返回值当帧指针。
- `user/exec-io/exec_io.asm`：image 3 追加四段 kill 验收：SIGINT 打断 sleep 且 handler 计数 1（-3）、SA_RESTART 后 sleep 返回 0、SIGTERM 默认终止父 wait 得到 `0x8000000F`、纯用户态 CPU 循环在 PIT 返回时执行 handler 后 exit(90)。数据 `0x401164` 子 PID、`0x401168` handler 计数；失败码 26..29；成功输出 `P11.8 KILL OK`。
- clean build：`kernel.bin=87,080B`（+1,440B）；text 86,819B、`.data=232B`、`.bss=16,700B`；`__bss_start=0x95440`、`__bss_end=0x9957C`，BSS 余量 2,692B、镜像余量 19,416B；image 3 3,208B。SHA256 kernel `d5a505837bb2938b26f00332b728bd6c98b4b9e520956742414c8669593881fe`、boot `c41c5f5d350976a553acc1da6992175c53b2e00885f088e9a649675143800bb7`、disk `35928ba63ec756e7eba671227d98a8aabf7a6a355c792259eb644ac8a4bc9dc6`。
- QEMU：主页面 `kt 4 s5 a1 OK`、control/render 57/43、idle 0%；V/ADDRESS userD `REAP1 6 img 3 a0 e0`、`SIG pending 00000000 last 17 count 11 child 11`；C 页 `EINTR 7`、`SLEEP b 18 w 14 tmo 16`、`IO b 11 w 8 tmo 1`、`WQ blk 11 one 8 all 0 dep 3`、`PREEMPTIONS 0 / EXP 0`；P5.3 `round 100/100 ... STRESS OK`、`PHYS 6/255`。
- 边界：`kill` 没有 uid/gid、进程组、会话、作业控制、`SIGSTOP/SIGCONT`、信号排队或实时信号；pending 是进程级，没有 per-thread pending、`SA_SIGINFO`、`SA_NODEFER` 或用户 `sigprocmask`；`SA_RESTART` 只覆盖阻塞 syscall 返回 -3 且返回点 `int 0x80` 的用户 handler 场景；不跨 P12。

## P12.1 只读 ramdisk 与最小文件 ABI

P12.1 在内核 rodata 内嵌一个只读 ramdisk，只提供单层文件名读取和 `open(path,flags=0)`；不接 ATA，不做写文件、目录、权限、cwd 或路径解析。旧 `read/close/write` 与 15/16/28/29 的 fd 语义不变。

- `kernel/fs/ramfs/ramdisk.asm`：16B 镜像头（magic `AEVR`、version 1、count 2、reserved），24B entry（16B NUL 文件名 + 4B offset + 4B size）；`hello.txt` 26B、`motd.txt` 30B，总 120B。
- `kernel/fs/ramfs/ramfs.c` + `include/kernel/fs/ramfs.h`：`ramfs_init()` 校验 magic/version/count/name NUL/offset/size 边界并解析到静态 `ramfs_files[4]`；`ramfs_lookup()` 16B 精确匹配；`ramfs_read()` 按 offset/len 复制，EOF 返回 0，非法参数 -1。
- `kernel/main/main.c`：`process_boot()` 之后、`arm_app_init()` 之前调用 `ramfs_init()`；失败走 `aevum_fail("ramfs","image","dependency",...)`。
- `include/kernel/proc/fd.h`：新增 `PROC_FD_RAMFS_FILE=5`；`struct proc_fd_entry` 改为 8B union + `kind:3/offset:24/reserved:5`，避免 BSS 越预算。
- `kernel/proc/fd/fd.c`：新增 `proc_fd_open_ramfs()`，flags 只接受 0，路径最多 16B 且必须 NUL，成功从 fd2 起分配；`read/read_block` 增加 ramfs 分支，copyout 成功后才推进 offset；write/write_block 返回 -1；close 之后 read 返回 -1；fork/exec 保留 file 指针与当前 offset。
- `arch/x86/cpu/syscall/syscall.c`：新增 `eax=32 open(ebx=path, ecx=flags)`。`kernel/proc/process.c`：新增 image4 extern 与 `image_id==4` 分支。`Makefile`：新增 ramfs.c、exec_ramfs.o、ramdisk.o 及汇编规则。
- `user/exec-ramfs/exec_ramfs.asm`：固定 `0x400000`，426B；验收 open/read/EOF/write 拒绝/close/非法 flags/不存在文件/motd，失败码 40..46，成功输出 `P12.1 RAMFS OK` 并 exit 0。ring3 代码页只剩约 5B，因此由 image3 在 P11.8 成功路径末尾 `spawn(4)` + `wait`，image4 非 0 时 image3 以 30 退出；image3 3,285B。
- 地址修正：用户镜像里的 `label + 0x400000` 会被最终链接解析成“内核符号 + 用户基址”，`intr_thread` 变成 `0x482045`、image4 路径变成 `0x48xxxx`；统一改为 `label - image_start + 0x400000`，入口回到 `0x400C6A`、路径回到 `0x40017C/0x40018F/0x400186`。
- clean build：`kernel.bin=89,064B`（+1,984B）；text 88,811B、`.data=232B`、`.bss=16,796B`；`__bss_start=0x95C00`、`__bss_end=0x99D9C`，BSS 余量 612B、镜像余量 17,432B；image3 `0x813A0..0x82075`，image4 `0x82080..0x8222A`，ramdisk `0x93B54..0x93BCC`。SHA256 kernel `9bfec731755cdb27dbe5781f231d8a92f6ccf1f24045cf4507c79794c2667d6b`、boot `c41c5f5d350976a553acc1da6992175c53b2e00885f088e9a649675143800bb7`、disk `068e091ab58368ac728504e7fb286ed5077d667786ffd62b2f9c9faeb835b9b1`。
- QEMU：主页面 `kt 4 s5 a1 OK`；V/ADDRESS userD `REAP1 6 img 3 a0 e0`、`CHILDREN live 0`、`SIG pending 00000000 last 17 count 11 child 11`；`THREAD tid 6 join 0 ... ok THRD`。image3 只有 image4 返回 0 才 exit 0，因此该证据覆盖 image4 全链路；console 文本无法从二进制 UART 直接抓取。
- 边界：单层文件名、最多 15 字符 + NUL；没有目录、`/`、cwd、路径规范化、长路径、权限、uid/gid、元数据；只读，没有 ATA/写文件/创建/删除/rename/truncate；没有 page cache、lseek、fstat、mmap、poll/select；fork 复制 file 指针和当前 offset，但父子 offset 各自独立，不是完整 POSIX 共享偏移；不跨 P12.2。

## P13.1 RT 就绪队列

P13.1 把 RT 任务的就绪队列从 fair 的 `vruntime` 扫描中拆出，fair 类保持原 CFS-lite；不改用户 ABI、idle 规则或任务状态机语义。

- `include/kernel/task.h`：`TASK_PRIORITY_MAX=3` 不变，新增 `TASK_RT_PRIO_COUNT=4`、`TASK_RT_NONE=0xFF`；声明 `task_rt_queue_audit()`。
- `kernel/task/task.c`：`struct task_struct` 新增 `u8 rt_prev/rt_next/rt_prio/rt_queued`；静态 `rt_head[4]`、`rt_tail[4]`、`rt_mask`；新增 `task_slot_index()`、`rt_dequeue()`、`rt_enqueue()`、`rt_pop_head()`、`rt_lowest_priority()`、`task_make_ready()`、`task_make_running()`、`rt_queue_reset()`。
- `task_pick_next()`：先查 `rt_mask`，有 RT READY 就取最高优先级队头；RT 队列为空才进入 fair 扫描，fair 扫描 `if (t->rt) continue;`。RT 同优先级 FIFO，高优先级抢占低优先级，同优先级唤醒不互相抢占。
- `task_schedule_irq()`：EXIT/BLOCK 先摘链；yield/tick 走 `task_make_ready()`；next 变 RUNNING 走 `task_make_running()`；RT 不递减 `slice_left`，`tick_defer` 在无抢占请求时为 1。
- `task_note_wake()`：先重置 RT 预算，再决定 `need_resched`；更高优先级 RT 或 RT 唤醒 fair 时置位，同优先级 RT 不抢占。
- `task_set_rt()`、`task_set_rt_budget()`、`task_priority_set()`：READY 任务入队；改优先级先摘链再按新优先级入队，避免槽号留在旧队列。
- `task_rt_budget_charge()` / `task_rt_budget_tick()`：预算耗尽摘链，补满后若 READY 重新入队并置 `need_resched=1`；throttle 期间不在 RT 队列。
- READY 写入口集中到 `task_make_ready()`：`task_create_common`、`task_wake_expired`、`task_wake_kthread_waiters`、`wait_queue_wake_one/all`、`task_wake`、`task_wake_process` 都已改；`task_terminate_threads()` 和 `task_zero()` 置 ZOMBIE/清零前摘链。
- `app/rtbench/rtbench.c`：新增 `RT_QUEUE_TEST`，创建 priority 1 的 `rtlow` 与 priority 0 的 `rtctl` 同跑，输出 `qerr`/`low_ticks`；`task_rt_queue_audit()` 只在 `AEVUM_RT_BENCH` 下编译，检查头尾、双向链、位图、`rt_queued/rt_prio` 和 READY 状态，0 表示一致。
- 构建口径：RT 队列测试 `kernel.bin=42,468B`；预算越界测试 `kernel.bin=42,692B`；普通构建 `kernel.bin=97,448B`、`bss=17,660B`、`__bss_end=0x9C1BC`。上一版 Q 页越过 `0x9C000` 476B，因此本轮 boot 第二段 96→104 扇区、总扇区 224→232，`AEVUM_KERNEL_END=0x9D000`，`kernel.bin` 上限 118,784B；BSS 余 3,652B。
- QEMU：队列测试 `miss=0 overrun=0 qerr=0 low_ticks=1010`；预算越界 `miss=0 throttle=1000 qerr=0 low_ticks=1010`；普通主页面正常启动，无 panic。
- 边界：只做 RT 就绪队列；fair 仍 16 槽线性扫描，没有 APIC/HPET one-shot、硬 CBS 截断、多核 per-CPU 队列、RT 组调度、deadline 继承或优先级天花板；本轮未单独构造同优先级 RT FIFO 任务级测试，也未实现 `pick_cycles` TSC 统计。

## P13.2 LAPIC one-shot 与 RT 预算硬截断

P13.2 在 P13.1 的 RT 队列上把预算执行器从“PIT tick 记账 + 事后 throttle”换成 LAPIC timer one-shot：1ms 伺服一次，2ms 强制摘链并重调度。PIT 100Hz 仍负责逻辑 tick 和 fair 4 tick 片。

- `include/arch/x86/lapic.h`、`arch/x86/cpu/lapic/lapic.c`：新增 LAPIC/HPET 探测、启用、PIT/TSC 校准、one-shot arm、EOI、1ms 验证；`Makefile` 加入 `arch/x86/cpu/lapic/lapic.c`。
- `config/memory.h`：新增 `AEVUM_KERNEL_MMIO_PT=0x15000`、`AEVUM_KERNEL_MMIO_BASE=0xFEC00000`、`AEVUM_KERNEL_MMIO_PDE=0x3FB`；`kernel/mm/address_space/address_space.c` 的 create/clone 复制同一 PDE 到用户页目录。
- `loader.asm`：新增 `lapic_timer_stub`，`SAVE_CTX 0,0x30`；`arch/x86/cpu/interrupt/interrupt.c` 在 IDT 装 `0x30` 门，`interrupt_init()` 末尾调用 `lapic_timer_init()`。
- `include/arch/x86/interrupt.h`：新增 `interrupt_arm_rt_budget()`、`interrupt_disarm_rt_budget()`、`interrupt_lapic_event()`、`interrupt_rt_cut_cycles()`、`lapic_timer_test_1ms_cycles()`、`lapic_timer_recalibrate()` 和 `servo/hard/armn/gap/fgap/cut/early/ifoff` 统计接口。
- `interrupt.c` 状态机：`lapic_available`、`lapic_ticks_ms`、`lapic_remaining_us`、`lapic_last_tsc_arm`、`lapic_cut_cycles`；`interrupt_arm_rt_budget()` 装 1ms；`interrupt_lapic_event()` 递减并重装，最后一次停计数返回 1；`task_rt_budget_end()` 调用 `interrupt_disarm_rt_budget()`。
- `kernel/task/task.c`：`task_schedule_irq()` 新增 vector `0x30` 分支，LAPIC EOI，不推进 `tick_total`、不做 vruntime/slice 记账；非最后事件 `task_rt_budget_expire()`，最后事件 `task_rt_budget_force_expire()` 置 `rt_throttled`、`rt_dequeue()`、`need_resched=1`。`include/kernel/task.h` 声明 force API。
- 校准：`lapic_timer_init()` 用 PIT 通道 0 mode 0、divisor 11932（10ms）数 LAPIC 倒计数；RT bench 在 `rt_calibrate()` 后用 TSC 10ms 窗口调用 `lapic_timer_recalibrate()`，再装 `ticks_ms` 做 1ms 验证。HPET 只 `hpet_init()` 启用并检查 `cap_hi`，不作为主校准源（QEMU HPET capability/实际计数不一致）。
- `app/rtbench/rtbench.c`：`RT_BUDGET_ONESHOT` 默认 1；输出 `lapic/tmr_ticks_ms/one_ms_us/servo/hard/armn/gap_us/fgap_us/cut_us/early/ifoff`；循环改为相对 `task_sleep_ticks(period_ticks)`，删除绝对 `rt_sleep_until()`，避免 tick 相位把唤醒统计拖坏。
- `app/arm/render/render.c`：Q 页底部框 `rtq_box(1,15,78,6)`，row19 加 `TIMER LAPIC 1MS / HPET REF`、`SERVO`、`HARD`，row20 保留下边框；row21 合并说明，row23/24 保留 FIFO/BURST 说明。
- 构建口径：普通 clean `kernel.bin=98,760B`、`text=98,494`、`data=232`、`bss=17,724`、`__bss_end=0x9C71C`、BSS 余 `0x8E4`；RT bench `kernel.bin=44,036B`、`text=43,771`、`data=228`、`bss=17,528`。
- QEMU 验收：必须带 `-icount shift=auto,align=off,sleep=off`；1000 周期得到 `servo=2000 hard=1000 armn=1000 gap_us=1000 fgap_us=1000 cut_us=2000 early=0 ifoff=0 qerr=0`，`tmr_ticks_ms=61,375`、`one_ms_us=1000`。默认 QEMU 无 `-icount` 时 IRQ 投递延迟，`gap_us≈3ms`、`hard=0~192`，不作为 P13.2 验收。
- 边界：单核；没有 IOAPIC 路由、HPET comparator 硬定时、多核 per-CPU LAPIC、RT 组调度、deadline 继承或优先级天花板；PIT one-shot fallback 未在禁用 LAPIC 的构建里回归；`miss/overrun/exec_max` 是墙钟口径，不能单独证明 2ms 截断。全量回归未重跑。

## P13.3 RT 预算契约、分段统计与背景负载矩阵

P13.3 不换调度算法，把 P13.2 的硬截断路径补成可回归契约：截断多久、截断后等了多久、恢复后实际跑了多久，分别记账；再用 bg=2/4/8 检查背景负载下的补跑和队列结构。

- `arch/x86/cpu/lapic/lapic.c` / `include/arch/x86/lapic.h`：新增 `lapic_cycles_us`，`lapic_timer_recalibrate()` 保存 `cycles_per_us`，新增 `lapic_timer_cycles_per_us()`。
- `arch/x86/cpu/interrupt/interrupt.c` / `include/arch/x86/interrupt.h`：新增 `lapic_cut_tsc`；硬截断事件记录绝对 TSC；新增 `interrupt_rt_cut_tsc()`、`interrupt_rt_cut_us()`。
- `kernel/task/task.c` / `include/kernel/task.h`：`task_struct` 增加 `rt_after_cut_cycles`、`rt_preempted`；新增全局 `rt_preempt_total`；`task_rt_budget_charge()` 在 `rt_preempted` 时累计实际执行周期；`task_rt_budget_begin()` 清零；`task_rt_budget_force_expire()` 置位、清 `rt_after_cut_cycles`、计数；新增 `task_rt_budget_preempt_total()`、`task_rt_budget_after_cut_cycles()`。
- `app/rtbench/rtbench.c`：新增 `cut_jobs`、`post_cut_sum_us/max`、`after_cut_sum_us/max`；输出 `preempt`、`cut_n`、`post_max_us`、`post_avg_us`、`after_max_us`、`after_avg_us`；旧 `overrun` 改名 `exec_wall_over`。`rt_work()` 只累计 ≤1ms 的循环间隔，超过 1ms 视为 throttle 挂起；这样 2ms 截断后恢复仍补跑剩余 1ms，不依赖绝对 TSC 起点。累计器用 u32 微秒，避免 u64 除法触发 `__udivdi3` 链接错误。
- `app/arm/render/render.c`：Q 页 row19 改为 `TIMER LAPIC 1MS  CUT <us>  SERVO <n>  HARD <n>`，`CUT` 用 `interrupt_rt_cut_us()`。
- 构建口径：普通 clean `kernel.bin=98,952B`、`text=98,677`、`data=232`、`bss=17,820`、`__bss_start=0x982A0`、`__bss_end=0x9C83C`、BSS 余 `0x7C4`（1,988B）。RT bg=2 `text=44,280`、`data=228`、`bss=17,624`；bg=4 `text=44,264`；bg=8 `text=44,269`。
- QEMU 验收：`-icount shift=auto,align=off,sleep=off`，bg=2/4/8 各 1000 周期。三级都得到 `hard=1000 cut_n=1000 cut_us=2000 servo=2000 armn=1000 gap_us≈1000 fgap_us=1000 early=0 ifoff=0 qerr=0`；`after_avg_us` 为 999/999/998，`post_avg_us` 为 9099/9180/9360。日志在 `tests/kernel/results/2026-11-28/`。
- 边界：`post_*` 是含 throttle 的墙钟，`after_*` 是恢复后实际执行时间；`miss/exec_wall_over/exec_max_us≈11ms` 是 3ms 工作对 10ms deadline 的预期结果，不能拿来否定 2ms 截断。矩阵只覆盖单核、`-icount`、bg=2/4/8；没有 IOAPIC、多核 per-CPU LAPIC、RT 组调度、deadline 继承或优先级天花板。全量回归未重跑。

## P13.4 可调度负载、2.1ms 边界与 Linux 对照

P13.4 不改内核代码，只补测试口径：把 `RT_WORK_US` 从 3000 降到 1500，验证预算内零截断；再用 2100 验证截断边界；同时给 Linux 基准加 `rtlat` 模式做同口径周期唤醒。

- Aevum 构建：`BUILD=build-p134-*`，`DEFS="-DAEVUM_RT_BENCH -DRT_BG_TASKS=N -DRT_BUDGET=1 -DRT_WORK_US=1500|2100 -DRT_BUDGET_ONESHOT=1"`；QEMU 仍带 `-icount shift=auto,align=off,sleep=off`。
- 可调度基线：bg=2/4/8 都是 `hard=0 cut_n=0 miss=0 exec_wall_over=0 throttle=0`，`lat_max_us=7/7/8`、`lat_p99_us=0`、`jitter_max_us=102/184/364`、`exec_max_us=1500`。
- 2.1ms 边界：bg=2/4/8 都是 `hard=1000 cut_n=1000 cut_us=2000 after_avg=99 after_max=99~100`，`post_avg=8203/8281/8460`；默认 10ms deadline 下 `miss=1000`、`exec_max≈10.3~10.5ms` 是 throttle 到下一 tick 的墙钟结果。
- Linux 改动：`tests/kernel/linux/bench/bench.c` 新增 `bench_policy=rtlat`，解析 `bench_rt_period_us/work_us/periods/deadline_us`；父进程 `SCHED_FIFO 99` 做绝对 `clock_nanosleep`，后台任务显式降到 `SCHED_OTHER`，统计 lat/jitter/exec/miss。
- Linux 镜像：i386 v6.18，`CONFIG_HZ=100`、`CONFIG_HZ_PERIODIC=y`、`CONFIG_HIGH_RES_TIMERS=n`、`CONFIG_NO_HZ=n`、`CONFIG_PREEMPT_NONE=y`、`CONFIG_SMP=n`；QEMU TCG，1 vCPU，3 次中位数。
- Linux 结果：bg=2 `lat_max=9946 lat_p99=9756 jitter=373 exec=1693 miss=1000`；bg=4 `9777/9396/321/1757/1000`；bg=8 `10686/9837/1205/1569/1000`。
- 结论：同口径 bg=4，Aevum `p99=0µs / max=7µs / miss=0`，Linux `p99=9396µs / max=9777µs / miss=1000`；Aevum 的优势是单核周期任务的唤醒确定性。Linux 不是 PREEMPT_RT；CPU 份额仍接近 Linux CFS（4 任务最大差约 0.9 个百分点），不能把这组数当 Linux 硬实时上限或通用性能结论。
- 边界：单核、QEMU/TCG；未覆盖 IOAPIC、多核 per-CPU LAPIC、优先级继承/天花板、PIT fallback、真实硬件；Linux 侧未测 PREEMPT_RT。日志和 `p134-matrix.md` 在 `tests/kernel/results/2026-11-28/`。

## P13.5 RT 互斥锁与优先级继承

P13.5 在 RT 队列和预算之上补最小互斥锁，验证“低优先级持锁、中优先级抢占、高优先级等锁”的经典反转。

- `include/kernel/rt_mutex.h` / `kernel/sync/rt_mutex.c`：新增 `struct rt_mutex`、`rt_mutex_init/ lock/ unlock/stats`；`lock` 在 owner 存在时调用 `task_rt_mutex_boost()`，再 `task_block_on()`；`unlock` 清 owner、`wait_queue_wake_one()`、`task_rt_mutex_restore()`。`Makefile` 的 `SRCS` 加入 `kernel/sync/rt_mutex.c`。
- `include/kernel/task.h` / `kernel/task/task.c`：`task_struct` 增加 `base_priority`、`pi_priority`、`pi_boosted`；`priority` 变为有效优先级；新增 `task_rt_mutex_boost()`、`task_rt_mutex_restore()`。`task_priority_set()` 改基准值，并保留 PI 提升，READY 任务重新入队。
- `app/rtbench/rtbench.c`：新增 `RT_PI_TEST`、`RT_PI_ENABLE`；夹具 `pilow`（RT 3）持锁后阻塞，`pimed`（RT 1）CPU-bound 3 tick，`rtctl`（RT 0）拿锁；输出 `PI_STAT` 的 `pi/rc/wait_us/low_lock/low_p/med_ticks/locks/waits/boost/restore`。
- 构建：`BUILD=build-p135-nopi|pi`，`DEFS="-DAEVUM_RT_BENCH -DRT_PI_TEST=1 -DRT_PI_ENABLE=0|1 -DRT_BG_TASKS=0"`。无 PI 3 次 `wait_us=36,303/38,406/37,993`、`med_ticks=3`；有 PI 3 次 `wait_us=7,552/7,945/7,858`、`med_ticks=0`、`boost=restore=1`，`low_p` 恢复 3。等待降到约 1/4.8。
- 构建体积：普通 clean `kernel.bin=99,048B`、`text=98,795`、`data=232`、`bss=18,044`、`__bss_end=0x9C97C`、BSS 余 1,668B；相对 P13.4 +96B 镜像、+224B BSS。RT 夹具镜像约 45.4KB。
- 边界：只做单层持锁 PI；没有嵌套锁、优先级天花板、死锁检测、递归锁、用户态 mutex 系统调用、PI 链、SMP；只提升 RT owner；夹具是内核任务，不是 ring3。全量回归未重跑，普通构建只做了启动 smoke。
- 证据：`tests/kernel/results/2026-11-28/p135-matrix.md`、`p135-pi-r1..r3.log`、`p135-nopi-r1..r3.log`。

## P13.6 RT 互斥锁的立即优先级天花板

P13.6 在 P13.5 的等待者 PI 上补静态立即天花板，验证“中优先级任务在 high 到达前抢占持锁者”的场景。

- `include/kernel/rt_mutex.h` / `kernel/sync/rt_mutex.c`：`struct rt_mutex` 增加 `ceiling`（-1 关闭，0..3 生效）；`rt_mutex_init(m, pi, ceiling)`；拿锁无 owner 时若 `ceiling < 当前有效优先级`，立即 `task_rt_mutex_boost(owner, ceiling)` 并记 `boost_count`。
- `rt_mutex_unlock()`：先 `task_rt_mutex_restore(owner)`，再 `wait_queue_wake_one()`，避免 wake 和 restore 之间被 PIT 抢占造成 `restore=0`。
- `app/rtbench/rtbench.c`：新增 `RT_PI_MODE=0/1/2`（无继承 / 等待者 PI / 立即天花板）和 `RT_PI_CEILING`，保留 `RT_PI_ENABLE` 旧别名；`pilow` 拿锁后记录 `lock_p`，`PI_STAT` 增加 `mode/lock_p`。
- 构建：`BUILD=build-p136-m0|m1|m2`，`DEFS="-DAEVUM_RT_BENCH -DRT_PI_TEST=1 -DRT_PI_MODE=0|1|2 -DRT_PI_CEILING=0 -DRT_BG_TASKS=0"`。三模式各 3 次：无继承 `wait_us=39,061/33,239/40,162`、`lock_p=3 med_ticks=3`；等待者 PI `7,661/9,856/11,519`、`lock_p=3 med_ticks=0 boost=restore=1`；立即天花板 `7,078/9,083/8,374`、`lock_p=0 med_ticks=0 boost=restore=1`。
- 构建体积：普通 clean `kernel.bin=99,048B`、`text=98,795`、`data=232`、`bss=18,044`、`__bss_end=0x9C97C`、BSS 余 1,668B，与 P13.5 相同；RT 夹具 `kernel.bin=45,700B`；普通 `disk.img` 8 秒启动 smoke 无 panic。
- 边界：单锁、静态 ceiling、仅 RT owner；没有多锁嵌套、ceiling 自动推导、PI 链、死锁检测、用户态 mutex ABI、SMP 或真实硬件。全量回归未重跑。
- 证据：`tests/kernel/results/2026-11-28/p136-matrix.md`、`p136-mode0-r1..r3.log`、`p136-mode1-r1..r3.log`、`p136-mode2-r1..r3.log`。

## P13.7 RT 互斥锁的多锁嵌套 PI 链

P13.7 在单锁 PI 上增加固定 2 层持锁栈，验证 high 等外层锁、owner 阻塞在内层锁时的链式提升。

- `include/kernel/task.h` / `kernel/task/task.c`：`TASK_RT_MUTEX_HOLD_MAX=2`；`task_struct` 增加 `pi_blocked_on`、`held_mutex[2]`、`held_mutex_depth`；新增 `task_rt_mutex_hold/unhold/held_depth/set_blocked_on` 和 `task_rt_mutex_boost_chain(task, priority, depth)`。boost_chain 先提升 owner，再沿 `owner->pi_blocked_on` 提升内层 owner，最多 2 层。
- `include/kernel/rt_mutex.h` / `kernel/sync/rt_mutex.c`：`struct rt_mutex` 增加 `chain`；`rt_mutex_init()` 默认 `chain=pi`，新增 `rt_mutex_set_chain()`；`rt_mutex_lock()` 无 owner 时检查持锁深度 `<2` 并 push，有 owner 时先写 `pi_blocked_on` 再链式 boost；`rt_mutex_unlock()` 按 LIFO unhold，只有最外层解锁才 restore。递归锁 -2，第 3 把锁 -1。
- `app/rtbench/rtbench.c`：新增 `RT_PI_CHAIN=1`、`RT_PI_CHAIN_ENABLE=0|1`；A/B 两把锁，`pimed`(RT2) 拿 B 后阻塞，`pilow`(RT3) 拿 A 后阻塞 B，`pburn`(RT1) 干扰，`pchainhi`(RT0) 等 A；输出 `PI_CHAIN_STAT`。
- 构建：`BUILD=build-p137-c0|c1`，`DEFS="-DAEVUM_RT_BENCH -DRT_PI_CHAIN=1 -DRT_PI_CHAIN_ENABLE=0|1 -DRT_PI_TEST=0 -DRT_BG_TASKS=0"`；切换 DEFS 前必须 clean，否则 Makefile 会复用旧对象。
- 各 3 次：chain=0 `wait_us=23,656/24,259/24,099`、`burn_ticks=3 med_p=2`；chain=1 `3,606/3,402/3,444`、`burn_ticks=0 med_p=0`。`a_boost=2 b_boost=1`，两次最外层 restore 各 1 次；6 次主循环 `miss=0 qerr=0`。
- 构建体积：普通 clean `kernel.bin=99,208B`、`text=98,930`、`data=232`、`bss=18,300`、`__bss_end=0x9CB1C`，BSS 余 1,252B；相对 P13.6 `kernel.bin +160B`、`bss +256`。RT 夹具 `kernel.bin=47,204B`；普通 `disk.img` 8 秒启动 smoke 无 panic。
- P13.6 回归各 1 次：mode0 `32,132 / lock_p=3 / med_ticks=3 / boost=restore=0`，mode1 `9,767 / 3 / 0 / 1/1`，mode2 `7,677 / 0 / 0 / 1/1`。
- 边界：固定 2 层，不提供任意深度、环/死锁检测、用户态 futex、SMP per-CPU 锁、IOAPIC 或真实硬件；任务异常退出不自动清锁。
- 证据：`tests/kernel/results/2026-11-28/p137-matrix.md`、`p137-c0-r1..r3.log`、`p137-c1-r1..r3.log`、`p137-normal-smoke.log`、`p136-reg-m0/1/2.log`。

## P13.8 全量回归与两层锁压力

P13.8 不做新调度机制，先把普通镜像上的旧验收重新跑一遍，再加两层锁压力。回归发现 P11.7 的真实失败，因此结论不是全绿。

- `app/rtbench/rtbench.c`：新增 `RT_LOCK_STRESS`、`out_i32()`、三把无 PI/无 ceiling 的 `rt_mutex` 和 `rt_lock_stress_run()`；1000 轮 `A -> B` / `B -> A`，首轮验证第 3 把锁与乱序解锁都返回 `-1`；`RT_BOOT` 改为 `P13.8`。
- 压力构建：`BUILD=build-p138-lock`，`DEFS="-DAEVUM_RT_BENCH -DRT_LOCK_STRESS=1 -DRT_PI_TEST=0 -DRT_PI_CHAIN=0 -DRT_BG_TASKS=0"`；`kernel.bin=45,604B`。
- 3 次 `LOCK_STRESS loops=1000 err=0 third=-1 lifo=-1 depth=0 a_locks=1000 b_locks=1000 a_waits=0 b_waits=0 a_boost=0 b_boost=0 a_restore=0 b_restore=0`；`lat_max_us=181/94/75`、`exec_max_us=1889/1907/1925`、`exec_wall_over=0`。
- 普通回归：P5.3 两轮 `100/100 STRESS OK`；P13.3 bg=2/4/8 均 `cut_n=1000 cut_us=2000 after_avg=999`；P13.4 1.5ms `miss=0 hard=0`，2.1ms `hard=1000 cut_us=2000 after_avg=99`；P13.6 三模式各 3 次均 `rc=0`，mode2 `lock_p=0 med_ticks=0`。
- **P11.7 失败**：image3 连续 6 次 `exit 6 st 25`，`thread_join` 期望 `-3` 实得 `0`。临时插桩显示 worker 先进入 ZOMBIE、父线程 join 时目标已退出；加长循环、`yield` 等 DONE、worker `sleep`、父线程延迟 clone 都未修复；插桩已回滚，未入库。P11.8/P12.1 未执行。
- 普通 clean 体积与 P13.7 一致：`kernel.bin=99,208B`、`text=98,930`、`data=232`、`bss=18,300`、`__bss_end=0x9CB1C`，BSS 余 1,252B。
- 边界：压力只覆盖无竞争两层加解锁；P13.8 不能标记全绿，下一步先修 join-EINTR/调度竞态再补跑 P11.8/P12.1。
- 证据：`tests/kernel/results/2026-11-28/p138-regression.md`、`p138-lock-r1..r3.log`、`p138-p53-r1/r2.txt`、`p138-v-address.txt`、`p138-v-slotpage.txt`、`p138-c-page.txt`、`p138-exit-r1..r5.txt`、`p138-p133-bg2/4/8.log`、`p138-p134-1500-bg2/4/8.log`、`p138-p134-2100-bg2/4/8.log`、`p138-m0/1/2-r1..r3.log`。

## P14.1 fair 静态最小堆就绪队列

P14.1 只改 fair 类的选任务结构，不改 RT 优先、idle 兜底和 PIT 片语义。

- `kernel/task/task.c`：新增 `fair_heap[16]`、`fair_pos[16]`、`fair_n`，键 `(vruntime, 槽号)`；`task_make_ready()` 入堆，`task_make_running()`、阻塞/退出/清零出堆；RT、idle、RUNNING 不进堆。`task_pick_next_impl()` 先选 RT，再取 `fair_heap[0]`，堆空才扫 idle。
- 窗口：P13.14 后旧 `0x9D000` 只剩 4B，boot 第二段 104→112 扇区、总 232→240，`AEVUM_KERNEL_END=0x9E000`，`kernel.bin` 上限 122,880B；BSS 余 4,100B。
- 构建：`kernel.bin=100,296B`、`text=100,047`、`data=232`、`bss=18,460`、`__bss_end=0x9CFFC`；A1 四任务 `52.80/26.40/13.60/7.20`、两任务 `88.80/11.20`，与 P13.14 基线逐位一致；普通镜像 4 次 CAPS 查询均返回 `A5 5A 06 08`。
- 边界：没有 `pick_cycles` 前后对照，不宣称堆更快；P13.14 三层锁和全量 RT 矩阵未重跑；相同 `vruntime` 用槽号而非轮转。

## P14.2 能力接口 ACK

P14.2 只补外部调用回执，不改变 `0x05` 路径帧、`0x06` CAPS 字段和调度语义。

- `include/kernel/capability.h`：新增 `AEVUM_CAP_FLAG_ACK` 与 `AEVUM_RESULT_OK/REJECTED/UNSUPPORTED`；`capability_get()` 的 flags 变为 PATH|BODY|RT|ACK。
- `drivers/serial/uart/uart.c`：新增 `FRAME_TYPE_ACK=0x07` 与 `uart_ack_frame()`；`F` 从只置 `serial_full_request` 改为返回 `UART_CMD_FULL`，使 `F` 也能被回执。
- `app/arm/app/app.c`：新增 `send_cmd_ack()`、`send_path_ack()`；P/B/J/R/F 执行后各回一帧 `[cmd,result,state,fault]`，`?` 仍只回 CAPS。
- 构建：`kernel.bin=100,488B`、`text=100,249`、`data=232`、`bss=18,460`、`__bss_end=0x9D0BC`；BSS 余 3,908B，镜像上限 122,880B。
- 验收：`?` flags=15；退化 P `[5,1,3,1]`；合法 P `[5,0,1,0]`；坏 B `[2,1,0,0]`；`F` `[4,0,0,0]`；全部 XOR 正确。
- 边界：`channels=0`，没有 heartbeat/急停/channel_set；UART 层长度越界帧不回 ACK。协议表见 `docs/kernel/capability-interface.md`。

## P15.1 分片读盘与内核搬到 1 MiB

P15.1 只向内核补两件事：把 virtio-blk 读盘改成多请求并发 + 片池预取，并把内核链接基址从 `0x80000` 抬到 `0x100000` 让 BSS 离开 EBDA/VGA。不改 guest 语义，不改交棒路径。

- `include/kernel/virtio_blk.h` / `kernel/disk/virtio_blk.c`：请求深度 `VIRTIO_BLK_DEPTH=8`，每槽 3 个描述符（头 + 数据 + 状态），`used.id` 按 `3*slot` 反查；新增 `virtio_blk_submit_read/reap/wait/read_multi`，单扇区 `virtio_blk_read` 变成 `read_multi(lba,sectors==1)` 的薄封装；`virtio_blk_handback()` 仍要在 `disk_boot()` 前写回 `sea_pfn`。
- `include/kernel/flow.h` / `kernel/disk/flow.c`：片池 64 片 × 64 KiB = 4 MiB，落在 `0x800000`（PDE 2，页表 `0x1A000`）；`flow_open(lba,sectors)` 预先登记请求，`flow_take(&win)` 取一窗 128 B（64 个 32 位字），栈上现读现取，只有该片未就绪才阻塞；同时最多 8 条在飞，对应 virtio 8 槽；`flow_stats()` 出 `miss/hit/depth`，`flow_bench(mb)` 用 PIT tick 计时跑固定体积。
- `boot.asm`：仍先把 240 扇区读到 `0x80000`，开分页后在 32 位下 `rep movsd` 搬 122,880 B 到 `0x100000` 再 `jmp`；`kernel.ld` 基址改 `0x100000`；`config/memory.h` 的 `AEVUM_KERNEL_BASE/END` 改 `0x00100000/0x001FF000` 并新增 `FLOW_PT`。
- **踩坑**：第一次冒烟面板空白，返回后机械臂页数值被写成 `4294967295`，干净重启直接黑屏。QEMU monitor 抓 `EIP=0x847d2` → `addr2line` 落在 `kernel/task/task.c:1704` 的 `sched_failed` 死循环；`nm` 显示 `__bss_end=0xA072C`，已越过 EBDA（`0x9FC00`）并压进 VGA（`0xA0000`），loader 的 `rep stosb` 把 BIOS 数据与图形区一起擦掉。抬基址后 `__bss_end=0x122CEC`，到内核栈池 `0x200000` 余约 900 KB。
- 构建：`kernel.bin=112,456B`（上限 122,880B，余 10,424B）；只剩 `ld` 的 RWX LOAD segment 警告。
- 验收：面板 B 键三次 bench `bench 64MiB 1820ms 35MB/s 288070win/s shard1024 miss1011 hit523277 d8`、`1930ms 33MB/s 271651win/s`、`1580ms 40MB/s 331827win/s`；Kali 盘详情正常（931.4 GB / 1953459617 sectors / MBR active / ext4 923.4 GB ACTIVE + swap 7.9 GB）；`ENTER` 交棒后 Kali 自己的 GRUB 与 LightDM 正常起来。
- 边界：`flow_*` 只能在核上下跑——用户地址空间 `address_space_create_user/clone` 只复制 `pd[0]/pd[1]/pd[3FB]`，没有 PDE 2；片池是固定 64 片、单盘单流，没有多盘并行、写路径、电梯排序或 DMA 聚合；`miss` 计数是按 1 MiB/1024 片口径统计的固定值，不是逐片缺失。

## P15.2 VBE 1280×800 字符栅格（已撤销，见 P15.3）

> 本节的代码在 P15.3 里整体撤掉了，保留原文只作为施工记录。结论提前写在这里：guest 不继承内核设的显示模式，这一层对交棒后的 Kali 窗口没有任何作用。

P15.2 只换显示后端：上层还是 80×25 个单元格、还是 `vga_cell/vga_flush` 那套接口，后端可以从 `0xB8000` 文本模式换成 1280×800 图形栅格。

- `boot.asm`：实模式 `int 10h AX=1130h BH=06h` 取 8×16 ROM 字模，`rep movsw` 拷到 `0x1000..0x1FFF`；内核 `vbe_init()` 立刻拷进 BSS 的 `font[4096]`，随后把 `0x1000` 归还 BIOS。
- `include/drivers/video/vbe.h` / `drivers/video/vbe/vbe.c`：不走 VBE BIOS 调用（要回实模式，且 1280×800 不是标准模式），直接用 QEMU stdvga（PCI `1234:1111`）的 Bochs DISPI 端口 `0x1CE/0x1CF` 写 `xres=1280 yres=800 bpp=32 virt=1280x800` 再 `ENABLE=0x41`；读回校验后用 `pci_mem_bar()` 取 BAR0，写 command bit1 打开内存译码，建 1000 条 PTE 直映射 4 MB 窗口（`AEVUM_VBE_PT=0x1B000`）。
- 写显存用 PAT/WC：`IA32_PAT`(0x277) 的 entry4 设 WC，PTE 置 bit7；`draw_cell()` 按 u64 写，一次落两个像素。80×25 个 16×32 格，8×16 字模 2×2 放大，CGA 16 色。
- `drivers/video/vga/text/vga.c`：`vga_flush()` 仍先把 4 KB 拷到 `0xB8000`（串口帧旁路和面板快照都读这块物理显存），再 `if (vbe_active()) vbe_present(shadow)` 逐格脏检测重画；`vga_vsync()` 在图形模式下直接返回，不再空等 100 Hz 环。上游 `vga_text/vga_cell` 一行未改。
- `kernel/main/main.c`：`address_space_boot()` 之后调 `vbe_init()`（必须在 PD 建好之后，否则 PDE 被覆盖）；失败就继续用文本模式。`kernel/pci/pci.c` 新增 `pci_mem_bar()`、`pci_write16()`（command 在 `0x04`，紧邻 status 有写 1 清零位，不能用 32 位写）。
- 面板新增 V 键（`0x2F`）做通路自证，提示行 `ENTER boot  B bench  V vbe  UP/DN select  R rescan  D back`。
- 构建：`kernel.bin=112,456B`、`__bss_end=0x122CEC`；新增 `AEVUM_VBE_FONT_BUF=0x1000`、`AEVUM_VBE_FONT_BYTES=4096`、`AEVUM_VBE_PT=0x1B000`。
- 验收：面板与机械臂页在 1280×800 下排版不变；V 键读数 `vbe fill 12603MB/s full 8000000cells/s`（整屏 2000 格 / 4 MB 重画约 0.25 ms）；交棒后 Kali LightDM 在 1280×800 正常显示。
- 一次误判：中途把画面掉帧归给 VBE，实际是 app 自身节奏，V 键实测整屏重画 0.25 ms 就否掉了这个猜测。
- 边界：只认 QEMU stdvga 的 DISPI 接口，真机需要另走 VBE BIOS 或 GPU 原生路径；字模是 8×16 双倍放大，不是原生 16×32 字形；没有画光标、没有滚动优化；分辨率固定 1280×800，没有运行时切换。

## P15.3 撤掉 VBE，显示回到 80×25 文本

P15.3 是一次减法：VBE 这套从 `8c6f4dd` 进来（P15.2），实测证明它既没解决目标问题、又让镜像变大，于是整体移除，显示回到 BIOS 留下的 80×25 VGA 文本模式。

- 起因：想提高**交棒后 Kali 桌面**的分辨率，先在内核侧把字符栅格从 80×25 提到 1280×800（P15.2），再提到 1920×1200（字格 3×3、2250 个 4KB 页跨 3 个 PDE）。两次都实测到 Kali 的 LightDM 能到对应分辨率，但那是 QEMU 的 `-device VGA,edid=on,xres=…,yres=…` 给的，不是内核给的。
- 关键事实：交棒后 guest 自己设显示模式。链式加载后 SeaBIOS/GRUB 先把 VGA 切回 720×400 文本，GRUB 再上 1280×720，X 起来才到 EDID 允许的模式；内核写过的 DISPI 寄存器在这条链里被完全覆盖。同一套内核、不带 EDID 时抓到过 1280×720 的 Plymouth 帧，就是反例。
- 交棒瞬间的"蓝屏"花纹也由此解释：文本模式下 QEMU 把显存前 32KB 当字符画，而那块显存里还是我们面板的像素，于是显示成蓝底加一排排灰白条纹，窗口同时缩成 720×400。属显示切换的中间态，不是崩溃；要消掉它，得在 `chain16` 跳转前自己设一次文本模式并清 `0xB8000`（未做）。
- 改动：删 `drivers/video/vbe/vbe.c` 与 `include/drivers/video/vbe.h`；`Makefile` 去掉该编译单元；`vga.c` 删掉 `vbe.h` 引用与 `vga_flush`/`vga_vsync` 里的 `vbe_active()` 分支；`main.c` 不再调 `vbe_init()`；`boot.asm` 删掉 `int 10h AX=1130h` 取 ROM 字模那段（没有消费者了）；`memory.h` 删掉 `AEVUM_VBE_FONT_BUF/FONT_BYTES/PT`；面板去掉 `V` 键与提示行里的 `V vbe`。
- 构建：`make clean && make` 通过，`kernel.bin=110,760B`（撤之前 112,456B，少 1,696B），`__bss_start=0x11B0C0`、`__bss_end=0x12068C`，到内核栈池 `0x200000` 余约 992KB。
- 验收：`-vga std` 启动，机械臂页与启动台面板都在 720×400 文本模式正常排版；按 `D` → `DN` → `ENTER` 交棒，Kali 正常起（进到它自己的引导画面）。显示相关的旧证据图（1280×800 内核页）只作为历史。
- 边界：文本模式是 80×25、CP437 字模，没有像素级排版；窗口尺寸从内核页到 guest 桌面会变（720×400 → guest 自己的模式），这是 guest 设模式的结果，内核侧不再参与。真要控 Kali 的分辨率只有两条路：QEMU 的 EDID 启动参数（外面上限），或 guest 里的 `xrandr`。


## P16 交棒竞态：复位没等完就还队列

P16 只改交棒可靠性：把 virtqueue 还给 SeaBIOS 时，先等设备真的复位完再写 `queue_pfn`。交棒语义、盘号识别规则、失败码都没动。

- 现象：`-smp 4 -m 2G` 交棒一路正常；换 `-smp 8` 或 `-m 4G`/`-m 6G` 后，按 `ENTER` 面板底部停在 `handoff: probing BIOS drive for virtio disk`，BSP 100% 空转 30 秒以上不前进，Kali 完全起不来。`-cpu host`/`-cpu max` 是另一回事：QEMU 直接报 `WHPX: Unexpected VP exit code 4`，guest 一条指令都没执行，与本条无关。
- 定位：给 `chain16.asm` 临时加逐盘诊断输出（试盘号、复位返回、读成功 y / 失败 x / 不匹配 n、`AH=42` 前后），8 核 2G 下居然打出 `..80:0yn81:0y81BkGRUB loading.` 并进 GRUB——同一份内核，加了几个 `int10` 就通了。说明不是"核数不支持"，而是**时序**：多出来的那点延时把竞态窗口错开了。
- 根因：`virtio_blk_handback()` 原来是 `status=0` 紧接着写 `QUEUE_SEL/QUEUE_PFN`。设备复位没走完时这次写会被丢掉，SeaBIOS 回来用的还是我们内核的队列页号（或干脆没接上），它的 `int13` 就对着自己的环死等。核数/内存变大后 WHPX 的调度节奏变了，这个窗口才稳定踩中。
- 修法：`kernel/disk/virtio_blk.c` 的 `virtio_blk_handback()` 改成三步——① 写 `status=0` 后轮询 `status` 直到读回 0（上限 1,000,000 次），再读 `QUEUE_SEL` 端口做 20,000 次固定延时（交棒前中断已不可靠，不用定时器）；② 写 `QUEUE_SEL=0` + `QUEUE_PFN=sea_pfn`；③ `ACK → DRIVER → DRIVER_OK` 逐级握手，`DRIVER_OK` 读不回来就置 `io_base=0` 让上层看见，不装作交棒成功。`chain16.asm` 在第一次 `int13` 前也补两轮 `in al,0x80; loop` 端口读延时，并撤掉了临时诊断输出（`.putc`/`.puthex`/`.nib` 一并删除）。
- 构建：`make -j6` 通过，`kernel.bin=110,824B`（比 P15.3 的 110,760B 多 64B，全是新加的等待与校验），距上限 122,880B 余 12,056B。
- 验收矩阵（同一台宿主、同一块 SanDisk Kali 整盘，全部按 `D` → `DN` → `ENTER`，都进到 Kali LightDM）：
  - `-smp 8 -m 2G`：GRUB → Kali 登录界面正常（修之前卡 probing）。
  - `-smp 8 -m 4G`：正常。
  - `-smp 8 -m 8G`：正常，作为默认配置。
  - 干净版（无诊断输出）在 `-smp 8 -m 8G` 下重测一遍同样正常，面板不再有多余字符。
- 边界与遗留：`-cpu host` / `-cpu max` 在 WHPX 下仍然一启动就挂，CPU 型号这条路走不通，guest 拿不到 AVX2；`handback` 的等待是阻塞式轮询，`status` 万一永不归零会耗掉那 1,000,000 次读（毫秒级）然后继续往下走，不会死锁；多盘同时交棒没有实现，`sea_pfn` 只记最后初始化过的那块盘。
