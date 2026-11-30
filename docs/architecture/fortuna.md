# Fortuna 架构

Fortuna 是目标 RISC-V 的新内核，代码在 `src/kernel/fortuna/`。它从零实现，
旧 x86 内核在 `src/kernel/host/console/robot/`，只作为行为和测试对照。

当前只有 F001，文件平铺：

```text
src/kernel/fortuna/
├─ types.h          # u8/u16/u32/s32
├─ process.h        # 进程描述符、状态、API
├─ process.c        # 16 槽静态进程表与状态迁移
├─ test_process.c   # host 单测
├─ Makefile
└─ README.md
```

## F001 结构

- 静态 `process_table[16]`，无堆分配。
- `process_alloc()` 线性找第一个 `UNUSED`，分配递增 PID，状态 `NEW`。
- 状态：`UNUSED / NEW / READY / RUNNING / BLOCKED / ZOMBIE`。
- `process_set_state()` 校验最小迁移；`process_set_current()` 只换当前指针。
- `process_release()` 只回收非当前描述符。

## 还没接

- RISC-V 启动、trap、UART、链接脚本、平台层。
- 进程上下文、内核栈、家族树、调度器。
- 地址空间、文件表、信号、并发保护。

Fortuna 不参与 Web 展示和订阅链路。旧 x86 内核仍是当前唯一可运行的裸机内核。
