# tools 目录索引

这一层只放**入口**。所有入口都在 `..\tools` 根或本文件列的位置，别处平级的 `.c` 都不是入口。

## 入口（五条命令）

| 入口 | 干什么 | 命令 |
| --- | --- | --- |
| `build.ps1` | 唯一编译入口：编核、编造件工具、编 GPU 训练器、生成文法数据 | `tools\build.ps1 -What driver\|initbig\|fresh\|train\|merge\|gram\|all` |
| `drive\restart.ps1` | 停进程、起 `server.js` + `driver.exe`、把权重接回上一次 | `tools\drive\restart.ps1 [-Build] [-NoBracket] [-Act 0.5]` |
| `drive\train.ps1` | 唯一训练入口：行为核在线学、语言离线批训（写回主件段 4） | `tools\drive\train.ps1 -State <主件>.state -Ability behavior\|lang -Exe <程序>` |
| `drive\train_long.ps1` | `train.ps1` 的语言分支实际干活的那层：分段批训、取最好一段、装回 | 由 `train.ps1` 调用，不单独敲 |
| `gram\gen_auto.py` | 从词性词典统计字级词典 `grammar\zh.auto` | 由 `build.ps1 -What gram` 调，见 `gram\README.md` |

## 部件（被入口编进二进制，不是入口）

- 核：`drive\driver.c` + `src\kernel\common\memoria\` 那 19 项（清单在 `build.ps1` 的 `$kernelSources`）
- 服务：`drive\server.js`
- 造件与装段：`gpu\initbig.c`（全新随机初值）、`gpu\m12mk.c`（装段 4）、`gpu\segput.c`（只搬段）
- 族与权重：`gpu\famnew.c`、`gpu\grow.c`、`gpu\m12pack.c`、`gpu\setlearn.c`、`gpu\share.c`
- 语料：`data\make_u16.c`、`data\charstat.c`
- 文法：`gram\src\{zh.bnf,zh.lex,zh.force}`（手写源，进库）+ `gram\gen_auto.py`（生成 `grammar\zh.auto`，`grammar\` 整个不进库）

## probe：一次性探针（不参与编译，留着当证据）

`tools\probe\` 下 17 个：`avoidtest.c`、`diag.c`、`fit_bp.c`、`fit_real.c`、`fit_test.c`、`gen.c`、`gram.c`、`gramlib.c`、`gramlib.h`、`stream.c`、`stream.h`、`lab-3d.ps1`、`lab-data.ps1`、`bk_ref.c`、`bp_ref.c`、`wscan.c`、`wstat.c`。

它们的定位是“当时量一件事”，不保证还能编、还能跑。要删就整目录删；要复跑某一条，先看它的头注释，别指望默认参数。

## 三条口径

1. 编译参数只写在 `build.ps1` 开头那段 `$shapeDefs`，改宽度、改词表改那里，不改命令行。
2. 训练只有一个入口 `train.ps1`；`train12m.exe` 是它调的 `-Exe`，不直接对外。
3. 权重主件一份、同一个 `.state`；语言在段 4、行为在段 1、学习参数在段 5，段号全族唯一。
