# common/proc — 进程与信号共享层

App（Fortuna，RV32 S-mode）与 Tiny（Fortuna Tiny，ESP32-C3 M-mode）是
**两个同水平的单内核**：各自持有进程表实例、调度接入和地址空间策略，
但“进程是什么”“信号怎么排队”只有这一份实现，两条内核都调用它，
不允许在任一侧再抄一遍。

## 分层规则

- `common/proc/` 只放**算法与数据结构**：位图、最低信号选择、屏蔽字归一化、
  SIG_IGN 丢弃、默认终止判定、进程槽分配、父子/进程组/会话查询、状态机。
- 内核侧只放**策略与载荷**：App 的 handler 要落在用户代码段、备用信号栈、
  `SA_RESTART` 现场、VFS fd、页表；Tiny 的静态入口、console fd、静态栈。
- **禁止**在内核里再写一遍共享层已有的循环。内核侧同名函数只做
  「状态守卫 + 一次共享调用」，不得包含第二份实现。
- 共享层只依赖 `proc_types.h` 里的 `proc_u8/proc_u32`，不 include 各内核的
  `types.h` 或任何私有头，不调用 libc；清零统一用 `proc_mem_zero()`
  （freestanding 下结构体赋值会落 `memcpy/memset` 符号）。

## 文件

目录本身是命名空间，文件名不再重复 `proc_` 前缀（与 `common/geometry` 一致；
只有类型头保留 `proc_types.h`，避免和内核 `types.h` 撞名）。

| 文件 | 职责 |
| --- | --- |
| `proc_types.h` | 信号号、`PROC_SIG_BIT(sig)=1u<<(sig-1)`、`PROC_SIG_SET_MASK=0x7ffffffe`、`enum proc_state`、`struct proc_sig`、`struct proc_desc`、`struct proc_table`、`proc_mem_zero` |
| `signal.c/h` | 信号生成/取出/查看/屏蔽字/handler 表/打断判定/默认终止/fork 继承 |
| `table.c/h` | 槽位分配与复用、PID 递增、父子查找、wait 可报告子进程选择、进程组与会话、reparent、状态迁移表 |

## 约定

- 信号位从 1 开始：`SIGTERM=15` → `1u<<14`。bit 31 永不使用，
  因此掩码合法域固定为 `0x7ffffffe`。
- `SIGKILL`/`SIGSTOP` 不可屏蔽、不可忽略、不可挂 handler；`proc_sig_mask_set`
  负责把这两位从任何输入里剔掉，调用方不需要重复判断。
- `SIG_IGN` 在**生成期**丢弃 pending，但记录 `last`，`sigpending` 不会看到它。
- `proc_sig_interrupt_pending` 与 `sigsuspend` 语义分开：前者回答“能不能打断
  阻塞系统调用”，`in_handler` 期间返回 0，`SIGCHLD/SIGCONT` 默认动作不打断。
- 进程表不持有内存：`slots` 由内核提供，`proc_desc` 必须是宿主对象的**第一个
  成员**，`(struct process *)desc` 才能安全还原（两侧都用编译期断言锁住）。
  `stride` 是一个宿主槽的字节数，描述符内嵌在更大结构里时按下标寻址仍正确。
- 状态机只允许 `PROC_STATE_*` 之间的白名单迁移；`UNUSED` 只能由
  `proc_table_release` 直接置位，不参与迁移表。
- 退出码统一用 `PROC_EXIT_STATUS(sig)` 表示“被信号终止”：高位
  `0x80000000` 标记 + 低 7 位信号号；普通退出码不置高位，
  `PROC_EXIT_IS_SIGNAL/PROC_EXIT_SIGNAL` 负责判读。stop/continued
  的 wait 事件码仍由各内核的 wait ABI 定义，不混进退出码。
- wait 的选择顺序固定在 `proc_table_wait_scan`：ZOMBIE 立即返回；否则
  `WCONTINUED` 事件优先于 `WUNTRACED` 停止事件，两者都没有才回退到第一个
  活着的子进程。`pid==0` 表示任意直系子进程；`first_out` 让内核区分
  “没有子进程（ECHILD）”和“有子进程但都不能报告（阻塞）”。
- fd 不在本层：App 的 fd 是 VFS 节点/管道引用，Tiny 的只有 console，
  载荷与操作都不同，属于“职责不同”，强行抽象只会造出假接口。

## 测试

```sh
cc -std=c11 -Wall -Wextra -Werror -I. signal.c table.c \
   ../tests/proc/test_proc_core.c -o /tmp/test_proc_core && /tmp/test_proc_core
```

App/Tiny 的 Makefile 各自把本目录编进 kernel 与 host 测试，两条内核跑同一份
`../tests/proc/test_proc_core.c`，任何一侧语义漂移都会在任一侧的 `make test` 里失败。
