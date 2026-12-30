# Aevum 目录结构

这份文档只回答一个问题：**什么代码放在哪一层，为什么放在那里**。目录按职责和运行边界划分，不按历史项目名划分。术语定义见 [docs/glossary.md](docs/glossary.md)。

## 目录总览

```text
Aevum/
├─ src/
│  ├─ kernel/                  # 内核（Kernel）
│  │  ├─ fortuna/              # RISC-V 内核，从零实现
│  │  ├─ fortuna-tiny/         # 同一套内核对象的 C3 最小板裁剪版
│  │  ├─ common/               # 两颗内核共用的可移植层：geometry / sched / rt / proc / control_proto / motion / libc
│  │  │  └─ tests/             # 共享层 host 测试，目录名表示“测的是谁”
│  │  └─ host/                 # 旧 x86 内核、串口桥、宿主适配（冻结，不参与改名）
│  ├─ architecture/            # AI 运行时（AI Runtime）
│  │  ├─ libertas/             # 身份、工具、通知、治理、安全，原 src/libertas
│  │  └─ memoria/              # 训练、生成、检查点，原 src/memoria
├─ experiments/                # 实验根目录，验证性代码放这一层
├─ engine/                     # 渲染引擎（Render Engine），保持独立
│  ├─ core/  graphics/  animation/  render/  formats/  loaders/  world/  character/  app/
│  └─ legacy/orb/              # 旧 Orb 引擎，内部子目录统一 orb-* 前缀
├─ control/                    # 控制平面（Control Plane）
│  ├─ contract.py              # 核心运行时登记与状态契约
│  ├─ registry.py              # 三个核心运行时登记
│  ├─ supervisor.py            # 多进程启动、停止、状态轮询
│  └─ relay-service/           # 纯内存中继，原 apps/relay（包名仍是 relay）
├─ interface/                  # 呈现层，只显示，不承载业务
│  ├─ web/                     # 展示页、3D 桌面、Forge 机械臂建模台、MrHua、CAD/Circuit 演示
│  ├─ desktop/                 # Electron 壳
│  ├─ console/                 # 旧 QML / Web UI
│  └─ hardware/                # 执行器节点固件
├─ ops/                        # 运维与构建
│  ├─ deploy/systemd/          # 原 apps/console/deploy
│  ├─ scripts/                 # 原 scripts；kernel/ 下是 QEMU、桥接与蓝牙脚本
│  ├─ tools/                   # 原 tools
│  └─ bin/ai-bridge/           # AI 动作桥接 C++ 源码
├─ docs/ tests/
├─ data/                       # 源码语料与固定数据
└─ build/                      # 构建时生成，不提交
```

## 三个核心运行时

| 核心运行时 | 代码位置 | 包入口 | 职责 |
| --- | --- | --- | --- |
| 内核（Kernel） | `src/kernel/fortuna` | `fortuna` | 目标 RISC-V 的新内核；F001 已实现架构无关的进程描述符、静态存放、状态和当前进程状态 |
| AI 运行时（AI Runtime） | `src/architecture/libertas`、`src/architecture/memoria` | `libertas` / `memoria` | 身份、工具、通知、治理、训练、生成 |
| 渲染引擎（Render Engine） | `engine/` | `engine/README.md` | 数学、PMX/VMD、VRM、Live2D、WebGL2 渲染 |

`control/` 是控制平面（Control Plane），不是第四个核心。它只负责登记核心运行时、启动和停止进程、汇总状态、转发消息；业务逻辑不进入这里。

## 目录边界规则

1. **底层模块放在更深的目录**。例如 `src/architecture/libertas/identity/user/`、`src/kernel/host/console/robot/kernel/task/`、`engine/render/pipeline/`。新内核文件少时直接平铺，不建只放一个文件的目录。
2. **同一层的一个文件只承担一个职责**。职责变多，就拆成子目录，不在同一层堆杂项。
3. **每个模块有 README**。目录 `README.md` 说明内容；`__init__.py` 只做导出，不写业务。
4. **旧代码不保留副本**。废弃实现直接删除；需要兼容入口时只保留一处 re-export。
5. **运行状态不混进源码**。`build/` 只放构建产物，不参与源码分层；运行期数据放到系统临时目录或部署侧，不再在仓库里保留空目录。
6. **同名目录只留一个**。同一条路径上不出现两个相同名字，也不让一个名字在同一个模块里指两种东西。已按此规则处理掉的：

| 旧 | 新 | 原因 |
| --- | --- | --- |
| `control/relay/relay` | `control/relay-service/relay` | 工程目录与包同名，路径里读两次 `relay` |
| `libertas/identity/identity` | `libertas/identity/profile` | 包套同名包，且无人引用 |
| `web/cad/js/cad/` | `web/cad/js/` | 页面目录已叫 `cad`，`js` 下再套一层 |
| `src/kernel/common/control` | `src/kernel/common/control_proto` | 与仓库根 `control/` 控制平面同名、职责不同 |
| `src/kernel/common/*/tests/host/` | `src/kernel/common/tests/<模块>/` | 六个模块各一套 `tests/host`；`memoria` 未迁，仍留在 `src/kernel/common/memoria/tests/host/` |
| `src/kernel/fortuna-tiny/tests/host/` | `src/kernel/fortuna-tiny/tests/` | 同上，`host` 是运行环境不是被测对象 |
| `src/kernel/fortuna-tiny/core` | `src/kernel/fortuna-tiny/kernel-core` | 与 `engine/core`、`common/*` 的同名目录混淆 |
| `scripts/` | `ops/scripts/` | `STRUCTURE` 早已规定脚本归 ops |
| `engine/graphics/core/gl-core` | `engine/graphics/gl` | 两层都叫 core，实际是 GL 封装 |
| `engine/animation/core` | `engine/animation/action` | 只放 `action-core.js` |
| `engine/character/live2d` | `engine/character/avatar-bridge` | 与 `render/live2d`、`formats/live2d`、`assets/models/live2d` 四处同名 |
| `engine/formats/live2d` | `engine/formats/live2d-motion` | 实际是 Live2D 动作解析 |
| `engine/assets/models/live2d` | `engine/assets/models/live2d-avatars` | 存的是模型资产，不是代码模块 |
| `engine/legacy/orb/{core,render,math,model,animation,extensions,utils}` | `engine/legacy/orb/orb-*` | 旧引擎内部七个子目录与现行 `engine/*` 同名 |

判定办法：`tests`、`js`、`css` 这类名字在同一工程内只出现一次；独立工程（`fortuna` 与 `fortuna-tiny`、各 web 子站）各自一套是允许的。冻结的 `src/kernel/host/` 不参与改名，其 `include/<x>` 与 `<x>` 的头文件镜像布局保持原样。

## Python 路径

`src` 拆成两个包根，包名保持不变：

```powershell
$env:PYTHONPATH = "$env:AEVUM_ROOT\src\kernel;$env:AEVUM_ROOT\src\architecture"
```

Linux：

```bash
export PYTHONPATH="$AEVUM_ROOT/src/kernel:$AEVUM_ROOT/src/architecture"
```

这样 `import fortuna`、`import libertas`、`import memoria` 保持原名，不需要批量改导入。

## 启动入口

```powershell
# 展示页：interface/web/index.html，静态打开或由 nginx 托管
# 3D 桌面：interface/web/desktop.html
# 中继
cd control\relay-service
python -m relay --port 8790
```

## 迁移对照

| 旧路径 | 新路径 |
| --- | --- |
| `src/fortuna` | `src/kernel/fortuna` |
| `src/libertas` | `src/architecture/libertas` |
| `src/memoria` | `src/architecture/memoria` |
| `apps/community/web` | `interface/web` |
| `apps/desktop` | `interface/desktop` |
| `apps/console/ui` | `interface/console` |
| `apps/console/bridge` | `src/kernel/host/bridge` |
| `apps/console/kernel` | `src/kernel/host/console/robot` |
| `apps/relay` | `control/relay-service` |
| `apps/console/deploy` | `ops/deploy/systemd` |
| `scripts` | `ops/scripts` |
| `tools` | `ops/tools` |
| `bin` | `ops/bin` |
