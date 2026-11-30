# ops：运维与构建

```text
ops/
├─ deploy/systemd/    # systemd、nginx、安装脚本
├─ scripts/           # 构建、训练、生成、桌面、发布脚本
├─ tools/             # 审计、检查、生成文档、性能工具
└─ bin/ai-bridge/     # AI 动作桥接 C++ 源码
```

`ops/` 只放可执行流程，不放业务实现；脚本只调用核心，不把核心代码复制进来。
