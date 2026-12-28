# 贡献规范

- 先读 `docs/architecture/code-map.md`，确认改动属于哪一层。
- 入口文件只做组装；业务逻辑进领域模块或对应运行时目录，不新建 `monitor_*` 旧后端目录。
- 单文件目标不超过 500 行；超过 800 行必须说明拆分受阻的原因。
- 新增公开函数、类和模块必须写 docstring；新增 HTTP 路由必须先说明挂在哪个运行时，不能再挂回已删除的旧后端。
- 提交信息写清楚“为什么改”，不要只写“更新”。
- 不提交口令、密钥、模型权重、构建产物和本机绝对路径。

## 构建口径

编译命令只写两个地方，别在文档、issue 或聊天里手敲一长串 `gcc`：

| 平台 | 入口 | 例子 |
| --- | --- | --- |
| Windows | `tools/build.ps1` | `.\tools\build.ps1 -What standard -Shape gpt2` |
| Linux / macOS / CI | `tools/build.sh` | `sh tools/build.sh gpt2` |

形状与词表只在入口文件的参数段改。改完要么整套重编，要么明确写“只影响哪几个产物”。

`-Shape` 说明：

- `std` — 256 宽、9 层、64 窗口，我们自己从零训的那一套。
- `gpt2` — 768 宽、12 层、12 头，直接吃 gpt2 权重，`.state` 约 495 MB。

形状宏一改，旧 `.state` 全部作废，提交说明里必须写出来。

Windows 上重编前先确认没有同名 exe 在跑（`std_chat` 这类常驻进程、正在对话的
`chat_talk.py` 都会占住文件），否则链接阶段报 `cannot open output file: Permission denied`，
看起来像代码错了，其实只是文件被占。

## 文档规范

- 路径一律写占位：`<repo>/tools/build.sh`、`<state 路径>`、`<编译产物目录>`。**不许出现本机盘符路径**，包括示例命令里的 `cd`。
- 每篇文档开头一行说清“这份文档回答什么问题”，不要用“简介”“概述”当标题。
- 标题从 `#` 开始，一篇文章只有一个 `#`；层级不跳级。
- 代码块必须标语言（`bash` / `powershell` / `c` / `text`）。贴输出用 `text`，别标成 `bash` 让人误以为能执行。
- 数字要给来源：哪个提交、哪次运行、哪个文件。凭印象的数不写进文档。
- `README.md` 与 `README.zh-CN.md` 必须同改，两边的表格行数对齐；只改一边视为文档缺陷。
- 新增文档要挂进 `docs/index.md`，不然等于没写。

## 提交与流水线

提交信息格式 `type(scope): 中文描述`，正文分四段：Why / What / Verify / Bounds。
类型只用：`feat` `fix` `perf` `refactor` `docs` `test` `chore` `build`。

推送后会自动跑三件事，本地能复现：

| 检查 | 本地复现 | 判据 |
| --- | --- | --- |
| 两端编译 | `sh tools/build.sh standard` + `gpt2` | 退出码 0 |
| 梯度检查 | `sh tools/build.sh grad && ./build/std_grad 4 1e-3` | max_rel < 1e-3 |
| 分词器对拍 | `sh tools/build.sh bpe && ./build/bpe_test <tokenizer.json>` | 词表 50257、merges 50000、内置用例无 `DIFF` |

流水线文件两份，内容同一个口径：`.github/workflows/ci.yml`（GitHub）、`.gitcode/workflows/ci.yml`（AtomGit / GitCode）。
后者需要平台给仓库开流水线内测资格，没开时不会触发，但文件本身要保持在位。

