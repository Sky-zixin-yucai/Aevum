# Fortuna API

Fortuna 目前没有 HTTP API，也没有稳定 syscall ABI。对外只有 F001 的 C 函数，定义在
`src/kernel/fortuna/process.h`。

## 进程接口

| 函数 | 作用 |
| --- | --- |
| `process_system_init()` | 清空 16 个槽和当前进程 |
| `process_alloc()` | 分配一个描述符，返回指针或 `0` |
| `process_release(p)` | 回收非当前描述符 |
| `process_find(pid)` | 按 PID 查找 |
| `process_at(index)` | 按槽号取描述符 |
| `process_capacity()` | 返回槽总数 |
| `process_count()` | 返回已用槽数 |
| `process_current()` | 返回当前进程 |
| `process_set_current(p)` | 只改当前指针，不切上下文 |
| `process_set_state(p, state)` | 设置状态并校验迁移 |
| `process_current_set_state(state)` | 设置当前进程状态 |
| `process_state_name(state)` | 状态名 |

这些接口不是公开网络契约。F001 只通过 host 单测验证。
