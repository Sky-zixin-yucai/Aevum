# Aevum 文档

文档索引。真正重要的入口在仓库根目录，这里只做导航。

## 先读这几份

| 文档 | 内容 |
| --- | --- |
| [../README.md](../README.md) | 项目是什么，代码在哪张表里 |
| [../PROGRESS.md](../PROGRESS.md) | 真实进度与当前缺口 |
| [../ROADMAP.md](../ROADMAP.md) | 阶段划分与下一步 |
| [../start_here.md](../start_here.md) | 新人入口，三条路 |
| [../CONTRIBUTING.md](../CONTRIBUTING.md) | 提交规范与代码质量要求 |
| [../CHANGELOG.md](../CHANGELOG.md) | 版本变更 |
| [../interface/web/README.md](../interface/web/README.md) | 社区平台本体 |
| [architecture/overview.md](architecture/overview.md) | 运行面、分层与边界 |
| [architecture/code-map.md](architecture/code-map.md) | 入口、领域模块与拆分规则 |
| [../SECURITY.md](../SECURITY.md) | 漏洞上报通道、处理时限与已知的设计选择 |

## 构建与流水线

| 文档 | 内容 |
| --- | --- |
| [contributing/guidelines.md](contributing/guidelines.md) | 编译口径、形状档、文档规范、提交与流水线判据 |
| [contributing/writing.md](contributing/writing.md) | 文档口径：语言与版本、人称、状态词、路径、结构、不写进文档的东西 |
| [../tools/build.sh](../tools/build.sh) | Linux / macOS / CI 的编译入口，与 `build.ps1` 同一份口径 |
| [../config.example.yaml](../config.example.yaml) | 本地网关配置的脱敏样例，复制成 `config.yaml` 再填 |
| [../.github/workflows/ci.yml](../.github/workflows/ci.yml) | 推送后自动跑的编译与检查 |

## 对外服务

| 文档 | 内容 |
| --- | --- |
| [../services/README.md](../services/README.md) | 对外接口层的规矩：只放接口不放算法，一个子目录一个能力 |
| [../services/llm/README.md](../services/llm/README.md) | 语言模型库：`Model` / `generate` / `chat`，以及 OpenAI 兼容的 HTTP 承载 |
| [../services/render/README.md](../services/render/README.md) | 渲染库：UMD + ESM 两个入口，动作接口与实测 |

## 训练与权重

| 文档 | 内容 |
| --- | --- |
| [train.md](train.md) | 训练：一个行为模型加能力参数、统一入口 `train.ps1`、参数位，以及“通用权重带强语言能力”尚未接通的通路 |
| [weights-family.md](weights-family.md) | 权重族：主件与旁注的命名、器官主件、原位落盘与归档 |
| [lang-import.md](lang-import.md) | 把外部模型落成 BPRT 容器：形状门、权重段布局、键名映射与转置判据、验收 |

## 机器人控制

| 文档 | 内容 |
| --- | --- |
| [design/robot-control-philosophy.md](design/robot-control-philosophy.md) | 身体自描述、几何能力与参数化动作的设计哲学和工程经验 |
| [design/toy-vehicle.md](design/toy-vehicle.md) | 车辆与 3R 机械臂的 glTF 模型、Forge 通用模型查看、内核在环 3D 联调与硬件顺序 |
| [kernel/fortuna-tiny.md](kernel/fortuna-tiny.md) | 100 元级 Fortuna Tiny 单车单板：目标、BOM、内核边界、可替换硬件与验收 |
| [kernel/roadmap.md](kernel/roadmap.md) | 当前硬件与内核路线 v2：单车单板、Tiny/App 两条 profile |

## 目录说明

| 目录 | 存放 |
| --- | --- |
| `api/` | 各模块对外接口说明 |
| `architecture/` | 架构总览、代码地图与三模块设计 |
| `adr/` | 架构决策记录，一篇一个决定 |
| `guides/` | 安装、开发、测试、部署的操作步骤 |
| `operations/` | 运维手册 |
| `security/` | 安全说明与基线 |
| `release/` | 发布流程 |
| `tutorials/` | 快速开始与示例 |
| `design/` | 设计稿与决策记录 |
| `faq/` | 常见问题 |

## 状态

页面文档已全部补齐，不再保留 0 字节占位。指标不保存一次性报告：需要数的时候跑 `python ops/tools/analyze.py` 现算，口径跟着脚本走。
