# kernel：内核核心

```text
src/kernel/
├─ fortuna/       # 目标 RISC-V 的新内核；当前 F001 架构无关进程层
└─ host/          # 旧 x86 内核、串口桥、宿主适配
```

`fortuna` 是新内核，先做 RISC-V bring-up 和通用核心。F001 文件少，全部平铺在
`fortuna/` 根目录；后续模块超过三个文件再建子目录。旧 `host/console/robot`
原位保留，只作为行为和测试对照，不再扩展功能。`host/bridge` 继续作为宿主侧串口桥。
