# Memoria 在整体架构里的位置

```text
浏览器 / Electron
   │  静态页面
   ▼
interface/web        展示页、看板（静态文件，可 nginx 托管）
control/relay-service        纯内存中继：会话、上下文、分片
src/kernel/host/bridge       串口帧 -> WebSocket
src/kernel/host/console/robot  引导、状态机、结构化错误、80×25 单元格
   │
   ▼
src/architecture/memoria      C++ 训练/生成；命令行运行，不再由 Python 监控服务拉起
```

## 边界

- 页面不直接碰内核，也不直接读权重文件；页面只读 `interface/web` 下的静态资源。
- 旧 Python 监控服务已删除，`8781` 不再是仓库的本地入口；需要模型数据时直接调用 Memoria 的命令行产物。
- 中继不保存对话内容；它和 Memoria 的记忆是两件事。
- Memoria 的权重、检查点和指标放在 `build/` 或部署侧目录，不提交。

## 目录映射

| 旧工作区 | 开源仓库 |
| --- | --- |
| `src/*.cpp` | `src/architecture/memoria/*.cpp` |
| `src/architecture/memoria/include/*.h` | `src/architecture/memoria/include/*.h` |
| `interface/web` | `interface/web` |
| `interface/desktop` | `interface/desktop` |
| `data/tinyshakespeare_3000.txt` | `data/tinyshakespeare_3000.txt` |

`src/kernel/host/console/robot`、`bridge`、`relay` 沿用开源仓库原有结构；职责划分不变。
