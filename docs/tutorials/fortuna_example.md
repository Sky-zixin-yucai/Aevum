# Fortuna 示例

当前没有端到端内核示例。最小验证是 F001 的 host 单测：

```bash
cd src/kernel/fortuna
make test
```

单测覆盖分配、查找、状态迁移、当前进程设置、回收和槽位复用。RISC-V 启动示例要等
bring-up 任务完成后再补。
