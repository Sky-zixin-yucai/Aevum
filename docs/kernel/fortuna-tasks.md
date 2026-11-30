# Fortuna 任务记录

Fortuna 是目标 RISC-V 的新内核，任务编号从 F001 开始。
F001 是架构无关的进程层，先在 host 上验证；RISC-V 启动、trap、UART 还没接。
旧 x86 内核只作为行为对照，不进入 Fortuna 的代码路径。

## F001 进程描述符、存放、状态、当前进程状态

状态：已完成。

实现：

- `types.h`
- `process.h`
- `process.c`
- `test_process.c`

范围：

- 16 个静态进程描述符槽，无堆分配。
- `process_alloc()` 线性找第一个 `UNUSED`，分配新 PID，初始状态 `NEW`。
- 进程状态：`UNUSED / NEW / READY / RUNNING / BLOCKED / ZOMBIE`。
- `process_set_state()` 校验最小状态迁移；`process_current_set_state()` 只改当前进程状态。
- `process_set_current()` 只换当前指针，不做上下文切换；`NEW / UNUSED / ZOMBIE` 不能成为当前进程。
- `process_release()` 回收非当前描述符，回到 `UNUSED`。
- `process_find()`、`process_at()`、`process_count()`、`process_capacity()` 提供查找和观测。

不在 F001：

- 进程上下文和栈。
- 父子关系和家族树。
- 调度器、就绪队列、优先级。
- 地址空间、文件表、信号。
- 中断关开和并发保护。

验收：

```bash
cd src/kernel/fortuna
make test
```

输出：

```text
fortuna process tests: OK
```

## 后续

- F002 进程上下文：寄存器现场、内核栈、切换入口。
- F003 进程家族树：parent/children、init、回收关系。
