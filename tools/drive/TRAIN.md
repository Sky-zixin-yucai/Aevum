# 启动训练

训练只有两条路：行为在 `driver.exe` 里在线跑，语言在 `train12m.exe` 里批训。两条都写同一份主件的不同段。

## 0. 前提

| 项 | 要求 |
|---|---|
| 主件 | `models/<id>.state`，头部 `TRPB`（BPRT 容器） |
| 程序 | 行为 `build/driver.exe`；语言 `build/train12m.exe` |
| 目录 | `build/train/` 存日志与最佳件 |

试点一律用副本，别拿在用的主件试：

```powershell
New-Item -ItemType Directory -Force -Path build\_t | Out-Null
Copy-Item -LiteralPath models\aevum\aevum.state -Destination build\_t\probe.state -Force
```

## 1. 行为训练（在线，每拍学）

直接起：

```powershell
build\driver.exe --state build\_t\probe.state --fast 2000 --act 1
```

经统一入口起：

```powershell
tools\drive\train.ps1 -State build\_t\probe.state -Ability behavior -Exe build\driver.exe -Fast 2000
```

入口只做一件事：拼成 `--state <主件> --fast <拍数>` 并把输出写进 `build\train\behavior.log`（UTF-8）。

看什么：

| 输出 | 意思 |
|---|---|
| `dh N dh=.. steer=.. v=.. head=..` | 每拍一行：高度变化、转向、车速、朝向 |
| `avoid: mood=.. front=.. steer=.. gain=..` | 当拍 skill 层的避障判决 |
| `fast: N steps, X s 倒车上限=0.80` | 收尾横幅 |
| `fast: path .. m, hits .., reverse .. % , rewards .., turn ..` | 里程、撞击、倒车占比、奖励、末态 turn |

实测参考：`--fast 8 --act 1` 在 618,512,748 B 的主件副本上，墙钟 24.4 秒（含载入与收尾落盘），退出码 0。

## 2. 页面在线（训练与看同时）

```powershell
tools\drive\restart.ps1                      # 只重启
tools\drive\restart.ps1 -Act 1                # 动作头全接管
tools\drive\restart.ps1 -Build -Act 1         # 改了 driver.c，重编再起
```

起完看 `build\srv.err` 的前几条（`restored` / `units` / `bracket`），页面在 `http://127.0.0.1:8091/forest.html`。

`-Build` 会先调 `tools/build.ps1 -What driver`；driver 正在跑时覆盖会失败，`restart.ps1` 会先停它。

## 3. 语言训练（批训，写段 4）

```powershell
tools\drive\train.ps1 -State models\aevum\aevum.state -Ability lang `
    -Exe build\train12m.exe -Corpus <语料片> -Holdout <留出片> -Minutes 240
```

流程：拷一份副本 → `train_long.ps1` 分段长跑 → 取 `best.state` → `segput` 只装回段 4 与段 5 → 核对段 4 步数。

`train_long.ps1` 是**离线**脚本：一段一进程、段间搬八件势能、断点续；由 `train.ps1` 调用，不直接跑——绕过它就没有段表核对与装回。

**现在这条跑不起来**：`train.ps1:86` 的 `Get-SegTable` 只认 `MCPK`（`0x4B50434D`），主件已经是 BPRT（`TRPB` / `0x42505254`），一进去就抛：

```
<主件> 不是 MCPK
```

这是容器换代留下的缝：行为分支不吃段表所以不受影响，语言分支的段表、`Get-ActStep`、装回核对全按 MCPK 写。要跑语言，先得让这三处认 BPRT 头（沿用 `bp_size/bp_get` 的头字段，不是另造解析）。

## 4. 判据

一轮训练只该动它该动的段，验法一致：

| 训练 | 该变 | 不该变 |
|---|---|---|
| 行为 | 段 1、`act/rig/v/w/exps` | 段 4、段 5 |
| 语言 | 段 4、段 5 | 段 1 的段表与长度 |

验段哈希用 `tools/train.ps1` 里那两个函数的口径（`Get-SegTable` + `Get-SegHash`），或 `tools/state/state_parts.py`。

## 5. 常见失败

| 现象 | 原因 |
|---|---|
| `collect2.exe: error: ld returned 1 exit status` | driver 还在跑，覆盖不了 exe；先停进程 |
| `不是 MCPK` | 拿 BPRT 主件走了语言分支 |
| `models 下有 N 份主件` | 自动发现不唯一，传 `-State` 指定 |
| 日志里中文成“鍊掕溅” | 没按 UTF-8 读原生输出；`train.ps1` 已处理 |
