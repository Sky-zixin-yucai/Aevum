# Fortuna

Fortuna 是目标 RISC-V 的新内核，不复用 `src/kernel/host/console/robot` 的 x86 代码。
F001 是架构无关的进程层，先在 host 上验证；RISC-V 启动、trap、UART 还没接。
旧 x86 内核原位保留，只作为行为和测试对照。

## 当前任务

- **F001 进程描述符、存放、状态、当前进程状态**：已完成（host 单测）。
- F002 进程上下文：未开始。
- F003 进程家族树：未开始。

## 目录

```text
fortuna/
├─ types.h          # 基础类型
├─ process.h        # F001 进程接口
├─ process.c        # F001 实现
├─ test_process.c   # host 单测
├─ Makefile
└─ README.md
```

F001 文件少，直接平铺，不建只放一个文件的目录。后续模块超过三个文件，
再按 `arch/`、`platform/`、`drivers/` 建子目录。

## F001 边界

- 16 个静态进程描述符槽，不用堆。
- 分配是线性找第一个 `UNUSED`，没有 free list。
- 进程状态：`NEW / READY / RUNNING / BLOCKED / ZOMBIE`。
- 状态迁移有最小校验；`process_release()` 直接回收非当前槽。
- `process_set_current()` 只改当前指针，不做上下文切换。
- 不包含父子关系、优先级、地址空间、文件表、信号。
- 单线程 bring-up 语义；中断关开和并发保护等调度器任务再补。

## 构建

Host 单测：

```bash
make test
```

预期：

```text
fortuna process tests: OK
```

Windows 下建议在 WSL 里跑，避免 ELF 不能执行的问题。
