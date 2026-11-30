# Fortuna API

Fortuna 目前没有 HTTP API。syscall ABI 只有最小两项，仍是内部试验契约。

## 调度接口

定义在 `src/kernel/fortuna/sched.h`。

| 函数 | 作用 |
| --- | --- |
| `sched_init()` | 清空线程表，建立 idle，当前线程设为 boot |
| `thread_create(fn, arg, priority)` | 建立静态栈上的内核线程，返回指针或 `0` |
| `thread_create_user(entry, stack_top, priority)` | 建立 U-mode 线程，初始 frame 在用户栈顶 |
| `thread_yield()` | 主动让出 CPU |
| `thread_sleep(ticks)` | 阻塞指定定时 tick |
| `thread_exit()` | 当前线程转 ZOMBIE，不再返回 |
| `sched_exit_current()` | trap 内把当前线程置 ZOMBIE 并请求重调度 |
| `sched_tick()` | 定时器 tick，推进时钟并唤醒到期线程 |
| `sched_on_trap(frame)` | trap 返回前决定是否换 frame |

优先级范围 0..31，数值越大越高；idle 固定 0。线程状态是
`UNUSED / READY / RUNNING / BLOCKED / ZOMBIE`。

## Sv32 接口

定义在 `src/kernel/fortuna/vm.h`：

- `vm_init()`：建根页表和用户二级表。
- `vm_enable()`：写 `satp`、`sfence.vma`，并设置 `sstatus.SUM`。
- `vm_satp()`：返回当前 `satp` 值，便于检查。

当前映射固定在 `vm.c`，没有 `vm_map()`、`vm_unmap()` 和页错误处理。

## syscall ABI

| 号 | 名称 | 参数 | 返回 |
| --- | --- | --- | --- |
| 1 | `SYS_WRITE` | `a0=用户缓冲区`，`a1=长度` | 写入字节数 |
| 2 | `SYS_EXIT` | 无 | 不返回 |

`a7` 是调用号；`ecall` 后 `sepc += 4`。用户指针只允许
`0x81000000..0x81002000`，当前只支持一个固定地址的程序。

## 中断接口

- `trap_init()`：设置 `stvec`。
- `timer_start()`：设置首个 SBI 定时器并打开 `sie.SSIE/STIE/SEIE`。
- `plic_init()` / `plic_handle()`：PLIC UART0 IRQ 10。
- `uart_enable_rx_irq()` / `uart_handle_irq()`：UART RX 中断和当前回显。

## F001 进程接口

定义在 `src/kernel/fortuna/process.h`，当前仅用于 host 单测：

`process_system_init()`、`process_alloc()`、`process_release()`、`process_find()`、
`process_at()`、`process_capacity()`、`process_count()`、`process_current()`、
`process_set_current()`、`process_set_state()`、`process_current_set_state()`、
`process_state_name()`。

F001 的 `process_set_current()` 只改当前指针，不做上下文切换。它还没有和
`sched.c` 合并，也不是 syscall ABI。

这些接口都是内核内部契约，不对外暴露。
