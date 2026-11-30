# Fortuna

Fortuna 是 Aevum 的目标 RISC-V 内核，代码在 `src/kernel/fortuna/`。
它从零实现，不复用旧 x86 内核的代码；旧 x86 内核只作为行为对照。

当前只有 F001：架构无关的进程描述符、静态存放、进程状态和当前进程状态。
RISC-V 启动、trap、UART 还没接，F001 只在 host 上跑单测。

## 当前文件

```text
src/kernel/fortuna/
├─ types.h
├─ process.h
├─ process.c
├─ test_process.c
├─ Makefile
└─ README.md
```

F001 文件少，直接平铺。后续模块超过三个文件，再按 `arch/`、`platform/`、`drivers/` 建子目录。

阅读顺序：本页 → [design.md](design.md) → [usage.md](usage.md) → [任务记录](../kernel/fortuna-tasks.md)。
