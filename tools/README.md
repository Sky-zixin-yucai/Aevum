# tools 地图

`tools/` 不放模型、不放产物，只放能被调用或编译的东西。根目录只剩三个入口，其余按“这文件为谁服务”进子目录。

路径一律写成仓库内相对路径；产物落 `build/`，权重落 `models/` 或 `dist/`。

## 一、四条链，各看各的

| 链 | 在跑的路径 | 入口 | 产物 |
| --- | --- | --- | --- |
| 构建 | `build.ps1` → `build/driver.exe` | `build.ps1` | `build/*.exe` |
| 行为 | `drive/driver.c`，一处，在线每拍学 | `drive/train.ps1 -Ability behavior` | `models/<id>.state` + `.state.act/.rig/.v/.w/.exps` |
| 语言 | `std/train.cu` 属内核侧，训练件在 `build/train12m.exe` | `drive/train.ps1 -Ability lang` | 写回主件段 4、段 5 |
| 页面 | `drive/restart.ps1` → `server.js` + `driver.exe --serve` | `drive/restart.ps1` | `http://127.0.0.1:8091/forest.html` |

另有一条与权重无关的链：`machine/`（RV32 模拟器）+ `kernel-image/`（fortuna 镜像）。

## 二、我要做什么，看哪里

| 我要 | 看这个 | 怎么跑 |
| --- | --- | --- |
| 编核 / 编任何程序 | `build.ps1` | `tools/build.ps1 -What driver -Shape gpt2` |
| 让页面上有车 | `drive/restart.ps1` | `tools/drive/restart.ps1 [-Build] [-Act 1]` |
| 训行为 | `drive/driver.c`（由 `drive/train.ps1 -Ability behavior` 起 `driver.exe`） | 见 `drive/TRAIN.md` |
| 给 `.act` 补训 / 加宽（不吃行为数据） | `probe/fit_real.c` | 手工编：`--data <文件> --model <文件>.act --dim 768 --steps N` |
| 训语言 | `drive/train.ps1` | `-Ability lang -Exe build/train12m.exe -Corpus <片> -Holdout <片>` |
| 造一份全新权重 | `gpu/initbig.c` | `tools/build.ps1 -What fresh` |
| 装语言块回主件 | `gpu/langput.c` / `gpu/segput.c` | `tools/build.ps1 -What langput` |
| 看容器里到底有什么 | `state/state_peek.c`、`state/state_parts.py`、`state/state_organ.py` | `build/state_peek.exe <state>` |
| 把 safetensors 变成本仓主件 | `state/gpt2_to_state.py` | `python tools/state/gpt2_to_state.py gpt2 <srcdir> <out.state>` |
| 对拍 C 前向与 transformers | `compat/` 六个脚本 | 先看各自头注释，参数都是位置参数 |
| 生成文法数据 | `gram/gen_auto.py` | `tools/build.ps1 -What gram` |
| 造语料 | `data/make_u16.c`、`data/charstat.c` | `make_u16 vocab / encode / verify` 三步 |
| 板子当核 | `drive/board.py` 或 `drive/board.c` | `server.js ... --bridge --board COM7` |

## 三、目录地图

### 根目录（只剩入口）

| 文件 | 作用 |
| --- | --- |
| `build.ps1` | 唯一编译入口；`$kernelSources` 与 `$stdDefs` 是唯一口径 |
| `build.sh` | 同口径的 Linux/CI 版（standard / gpt2 / bpe / grad / selftest） |
| `README.md` | 本文件 |

### `std/` —— 语言侧（同一份 `lang.c` 的五个程序 + 三件自测）

| 文件 | 作用 | 状态 |
| --- | --- | --- |
| `std_train.c` | 标准层 CPU 训练循环（`bps_run/bps_back/bps_apply`） | 在跑（`-What standard`） |
| `std_say.c` | 文本进文本出（BPE + 采样） | 在跑 |
| `std_chat.c` | 常驻一次前向，给对话后端用 | 在跑 |
| `std_check.c` | 前向→导出→读回→再前向，比两次 logits | 对拍 |
| `std_export.c` | 训练产物导出成 safetensors + config + 分词器 | 在跑 |
| `std_import.c` | 别人 safetensors 收成 `.state`（单向） | 备用 |
| `std_nats.c` | 只算损失不动权重 | 诊断 |
| `std_grad.c` | 小配置中心差分梯度检查 | 在跑（`-What grad`） |
| `bpe_test.c` | 分词器往返自测 | 在跑（`-What bpe`） |
| `langd.c` | 语言核独立进程（一个进程一套形状） | 备用 |
| `load_check.c` | 读别人的 safetensors，前向一次写 `logits_c.bin` | 对拍 |

### `state/` —— 容器与器官

| 文件 | 作用 | 状态 |
| --- | --- | --- |
| `state_selftest.c` | 写读往返、篡改必拒、老档仍认 | 在跑（`-What selftest`） |
| `state_peek.c` | 只验 `bp_set` 吃不吃这份容器，打印头字段 | 诊断 |
| `state_parts.py` | 段级拆合（wte / layerNN / lnfw / lnfb / wpe） | 备用 |
| `state_organ.py` | 器官级拆合（主件 + 外放器官），双向逐件校验 | 在跑 |
| `gpt2_to_state.py` | safetensors → BPRT 容器 | 在跑（造主件） |

### `gen/` `net/`

| 文件 | 作用 |
| --- | --- |
| `gen/gen_uni_table.py` | 生成 `bpe_uni.h` 的 Unicode 类别区间表（一次性，产物已在 `src`） |
| `gen/gen_config_example.py` | 从 `config.yaml` 生成脱敏样例 |
| `net/wild_server.py` | 网络荒野世界服务器（静态站 + 世界） |

### `drive/` —— 核、桥、页面、训练入口

| 文件 | 作用 | 状态 |
| --- | --- | --- |
| `driver.c` | **行为核本体**：世界、`rig_step`、`skill_drive`、`--serve` / `--fast` / `--hprobe` | 核心 |
| `server.js` | 静态根 + WebSocket 转发 + UDP 指令口；`--act` 等开关原样透传 | 在跑 |
| `restart.ps1` | 停旧进程（只停带 `server.js` 的 node）+ 起服务 + 接回权重 | 在跑 |
| `train.ps1` | 唯一训练入口：`behavior` / `lang` 两支 | 在跑 |
| `TRAIN.md` | 怎么启动训练、看什么、判据 | 文档 |
| `train_long.ps1` | 语言分段长跑：一段一进程，段间搬势能，断点续 | 只由 `train.ps1` 调 |
| `train_plain.ps1` | 语言单进程到底 | 备用 |
| `train_win.ps1` | 独立窗口跑 GPU 训练 | 备用 |
| `board.c` | 板桥 C 版，`#include "driver.c"`，不重写世界 | 备用 |
| `board.py` | 板桥 Python 版，把 S31 串口说成 driver 的 JSON | 备用 |
| `emb_stream.py` | 常驻向量流（边产边训，`.idx` 原子替换） | 备用 |
| `make_proj.py` | 用整批 hidden 求投影矩阵（AEPRJ） | 备用 |
| `u16_to_text.py` | 把 u16 片按训练窗解码成文本 | 备用 |
| `lexbuild.c` | 词性词典 + 语料 → 字级词典（`gram/zh.lex` 格式） | 文法链 |

### `gpu/` —— 造件、装段、切块

| 文件 | 作用 | 状态 |
| --- | --- | --- |
| `initbig.c` | 按当前档造全新语言权重，落单段 `.state` | 在跑（`-What initbig/fresh`） |
| `m12mk.c` | 12M 行为模型落盘（与小车同一套规则） | 在跑（`-What merge`） |
| `langput.c` | 训练产物的语言块换进主件段 1 | 在跑（`-What langput`） |
| `segput.c` | 段级覆盖：只动指定段 | 在跑（语言装回） |
| `setlearn.c` | 改段 5 的语言学习率与退火除数 | 备用 |
| `famnew.c` | 按族规则从父族生成新个体 | 备用 |
| `grow.c` | 1.45M `.act` 长到 12M，函数保持 | 备用 |
| `m12pack.c` | 十二张表按器官散开 / 合拢，带 manifest | 备用 |
| `share.c` | 数据过一遍行为核，只写回段 1 | 备用 |
| `s31pack.py` | 压到 S31 板核容量 | 备用 |

### `probe/` —— 一次性探针

“当时量一件事”，不保证还能编、还能跑。要复跑先读头注释。

只有 `gramlib.c` `.h` 还在链上（被 `$kernelSources` 引用，是 `driver --gram` 的判据）。`fit_real.c` 是给 `.act` 补训/加宽的探针，不在行为训练链上。

其余：`avoidtest.c` `diag.c` `fit_bp.c` `fit_test.c` `gen.c` `gram.c` `gramrate.c` `stream.c` `.h` `bk_ref.c` `bp_ref.c` `wscan.c` `wstat.c` `lab-3d.ps1` `lab-data.ps1`。

### `compat/` —— 对拍

| 文件 | 对什么 |
| --- | --- |
| `check_bpe.py` | C 分词器 vs HF tokenizer 的 id |
| `check_gpt2.py` | transformers 前向 vs C 侧 `bps_forward` |
| `np_gpt2.py` | 不依赖 transformers 的 numpy 裁判 |
| `check_export.py` | 导出目录能不能被 transformers 直接吃 |
| `verify_std.py` | 标准主路径逐位比对 |
| `verify_tok.py` | 别人视角：AutoTokenizer / AutoModel 能不能用 |

### `data/` `hooks/` `kernel-image/` `machine/` `gram/`

| 路径 | 作用 | 状态 |
| --- | --- | --- |
| `data/charstat.c` | 数 jsonl 里有多少种字符、未登录率 | 备用 |
| `data/make_u16.c` | jsonl → u16 id 流（vocab / encode / verify） | 备用 |
| `hooks/check_host_paths.py` | pre-commit：拦文档与配置里的本机盘符 | 在跑 |
| `hooks/check_lf.py` | pre-commit：流水线与 shell 必须 LF | 在跑 |
| `kernel-image/mk-fortuna.ps1` | 产出 fortuna 镜像（ELF + sha256） | 另一条链 |
| `machine/main.c` | 机器入口（交互 / 批处理） | 另一条链 |
| `machine/rv32.c` `.h` | RV32IMAC 机器本体（UART / CLINT / PLIC） | 另一条链 |
| `machine/mtest.c` | Windows 下 UART 输出的控制台比对 | 另一条链 |
| `machine/win32.c` | 自造机器的窗口外壳 | 另一条链 |
| `gram/gen_auto.py` | 从词性词典统计 `grammar/zh.auto` | 在跑 |
| `gram/src/zh.bnf` `.lex` `.force` | 手写文法源（进库） | 在跑 |
| `gram/README.md` | 文法数据怎么做出来的 | 文档 |

## 四、行为训练只有一处

`drive/driver.c`，早就有的那份：

1. 每拍 `rig_step`：世界 → 特征 → 量化成 token → 同一份权重前向 → `act_step` → 合成动作。
2. 反馈由 `act_credit` 按 `prog` / 奖励 / 撞击发给 `act`，每 50 拍落盘。
3. 更新规则不在 `driver.c`，在 `src/kernel/common/memoria/apply_act.c`；`driver.c` 只喂特征和信用分。

`probe/fit_real.c` 不吃行为数据、不进这条链：它拿字节流给 `.act` 做补训与加宽，属于存档级探针。

行为训练没有语料文件；只有语言训练才吃 `.u16` 片。启动方式见 `drive/TRAIN.md`。

## 五、约定与坑

1. **形状只有一处**：`src/kernel/common/memoria/shape.h`。`build.ps1` 只认 `-Shape std|gpt2|tiny`，不许再用 `-D` 传数值；漏传档名会直接 `#error`。
2. **编 driver 前必须停进程**：`driver.exe` 在跑时 Windows 不让覆盖，会报 `ld returned 1 exit status`。要停的是 `driver` 进程和命令行里带 `tools\drive\server.js` 的那个 node。
3. **IDE 也要档名**：`.vscode/c_cpp_properties.json` 的配置必须带 `AEVUM_SHAPE_*`，否则 IntelliSense 在 `shape.h` 的 `#error` 之后把 `ATT_DIM / ATT_CTX / BP_HID` 全标成“未定义标识符”。
4. **训练对象自动发现**：`restart.ps1` / `train.ps1` 从 `models/` 下取唯一一份 `.state`；有多份会报错，要显式传 `-State`。
5. **`gram` 的解释器不是 PATH 上第一个**：`Build-Gram` 按 `AEVUM_PY` → 仓库旁 venv → PATH 依次试，只认能 `import jieba` 的。
6. **`probe/` 不维护**：要删就整目录删；要复跑先看头注释。

## 六、三条口径（沿用）

1. 编译参数只写在 `build.ps1` 开头那段，改宽度、改词表改那里，不改命令行。
2. 训练只有一个入口 `train.ps1`；`train12m.exe` 是它调的 `-Exe`，不直接对外。
3. 权重主件一份、同一个 `.state`：语言在段 4、行为在段 1、学习参数在段 5，段号全族唯一。
