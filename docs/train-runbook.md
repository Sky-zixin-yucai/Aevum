# 训练运行手册

`tools/drive/train_long.ps1` 的运行配置：起跑方式、参数默认值、落盘时机、吞吐实测、已知约束。

设计口径见 [train.md](train.md)，权重族命名见 [weights-family.md](weights-family.md)。本文描述的是实现现状与实测结果，不含设计意图。

适用版本：提交 `6297470`（2026-12-27）及工作区当前状态。参数默认值随代码变动，以 `param` 块为准。

## 两条训练路径

| 路径 | 入口 | 权重形状 | `.state` 魔数 | 状态 |
| --- | --- | --- | --- | --- |
| 老 GPU 训练器 | `train12m.exe` + `tools/drive/train_long.ps1` | 3328 宽切片/子核 | `BP_MAGIC5` | 能训老权重，**读不了新档** |
| 标准层 CPU 训练 | `tools/std/std_train.c` | 256 宽、9 层、gpt2 结构 | `BP_MAGIC6` | 能训、能导出，**读不了老档** |

两者互不认对方的权重，也不共用同一个可执行文件。第一至八节是第一条路径；标准层在第九节。

---

## 一、起跑

以下为语言分支、连跑、绑片、每万样本落盘的完整调用。尖括号为调用方需填的路径：

```powershell
$logs = '<输出目录>'

# 可选：启用向量分支时才需要，不设则纯语言训练
$env:AEEMB     = '<TAEC 向量流文件>'
$env:AEPROJ    = '<AEPR 投影片>'
$env:AEEMBIDX  = '<向量流 .idx>'
$env:AEEMBGRP  = '8'      # 一个向量组覆盖几个窗，须为 BP_TILE 的整数倍
$env:AEEMBWAIT = '1'      # 向量未产够时轮询等待

pwsh -NoProfile -File tools\drive\train_long.ps1 `
  -Exe        '<train12m 可执行文件>' `
  -Model      '<起点权重件>' `
  -State      '<通用主件，学习率只从段 5 取>' `
  -Corpus     '<语料片，可通配或逗号分隔>' `
  -Holdout    '<留出片>' `
  -Batch      10000 `
  -SegChunk   10000 `
  -CkptEvery  10000 `
  -Shard      58 `
  -Segments   200 `
  -Minutes    240 `
  -KeepGoing `
  -OutDir     $logs `
  -NoAutoGrid `
  -Nblk       72
```

`-Nblk` 与 `-NoAutoGrid` 必须成对给出。额度层按 SM 数推导块数，本机（SM 36）推导结果为 2,160 块，每块约 125.7 MB，超出显存容量；关掉额度层退回 `-Nblk` 指定值。

---

## 二、参数默认值

默认值均取自 `train_long.ps1` 的 `param` 块，行号为该文件内位置。

| 参数 | 默认 | 行号 | 含义 |
| --- | --- | --- | --- |
| `-Model` | 必填 | 15 | 被训的权重档 |
| `-Corpus` | 必填 | 16 | 语料片，可单值、逗号串或通配 |
| `-Exe` | 必填 | 20 | 训练可执行文件 |
| `-OutDir` | `build\run` | 19 | 中间产物与日志目录 |
| `-SegSamples` | 0 | 21 | 段长；0 表示一段走一遍语料。`-KeepGoing` 下不参与 |
| `-Segments` | 200 | 25 | 段数上限 |
| `-Batch` | 4096 | 30 | 一批窗数 |
| `-Nblk` | 64 | 31 | 常驻块数；须 ≤ SM × 每 SM 驻留块数 |
| `-Waves` | 30 | 34 | 额度层的波数 |
| `-Shard` | 0 | 37 | 分片机绑片；0 不绑 |
| `-Block` | 256 | 39 | 线程块大小 |
| `-Stride` | 64 | 45 | 取样步进（词元）；64 表示窗不重叠 |
| `-Spk` | 14 | 50 | 每行参与的通道数，0 为全通道稠密 |
| `-Minutes` | 240 | 42 | 时间预算，到点由看门线程停进程 |
| `-KeepCkpt` | 3 | 40 | 保留的检查点份数 |
| `-CkptEvery` | 1000000 | 147 | 中途检查点间隔（样本） |
| `-SegChunk` | 0 | — | 结算点间隔；0 退回 `-Batch`。非 `-Batch` 整数倍会在批中间结算，产出空账行 |
| `-Holdout` | 空 | 18 | 留出片。留空时留出即训练集，日志会提示读数偏乐观 |

向量分支五个环境变量：

| 变量 | 作用 |
| --- | --- |
| `AEEMB` | TAEC 格式向量流文件 |
| `AEPROJ` | AEPR 格式投影片，把 hidden 均值投影到向量维度 |
| `AEEMBIDX` | 已完成组数索引，缺省为 `<AEEMB>.idx` |
| `AEEMBGRP` | 一个向量组覆盖的窗数 |
| `AEEMBWAIT` | 置 1 时向量不足则等待，不使用则读到哪算哪 |

---

## 三、`-Shard` 的实测影响

同一起点、同一语料、同一前 6 万样本，两种设置各跑一次：

| 配置 | 训练 | 留出 |
| --- | --- | --- |
| 不绑片 | 10.8092 | 10.77 |
| `-Shard 58` | 10.1530 | 9.4531 |

绑片后留出损失越过 10；不绑片时长期停在 10.7 附近。

需要说明的是：这个对照同时改变了读取顺序、批内取样构成与光标推进方式，两个读数之间并没有做隔离实验，因此只能确认"两种配置的读数不同"，不能据此断定差距全部来自读取连续性。

---

## 四、落盘时机

| 产物 | 触发点 | 连跑下的行为 |
| --- | --- | --- |
| `ckpt_<n>.state`、`.state.qi`、`.state.prev` | 每 `CkptEvery` 样本 | 同名前缀滚动覆盖，76 MB 全量写 |
| `best.state`、`best_<nats>.state` | 留出损失创新低 | 随 EVAL 触发 |
| `mom.bin`、`slots.bin`、`conn.bin`、`connce.bin`、`nbat.bin` | 训练循环整体结束（`src/kernel/common/skill/gpu/train.cu:4525-4532`） | 连跑时段长为整条语料，进程不退出则中途不产生 |
| `detail.log`、`train.log`、`train.csv`、`state.json` | 每个段或结算点 | 实时追加 |

`CkptEvery` 只控制权重件与 `.qi`。旁路势能五件不受该参数控制，这是当前实现的边界，见第六节第 3 条。

---

## 五、吞吐

单机单次实测，RTX 5060 Ti 16 GB、SM 36、常驻 2 块/SM，形状宏 `-DBP_HID=3328 -DATT_DIM=128 -DATT_CTX=64 -DBP_VOCAB=50257`。这些数字用于横向比较各配置的相对代价，不代表其他硬件或形状下的性能。

| 配置 | 样本/秒 |
| --- | --- |
| `Batch 65536`，无向量流 | 3,344 |
| `Batch 65536`，并行向量流，8 窗一组 | 1,542 |
| `Batch 65536`，并行向量流，32 窗一组 | 1,575 |
| `Batch 65536`，`AEEMBWAIT` 同步等向量 | 1,616 |
| `Batch 10000`，不绑片 | 800–1,000 |
| `Batch 10000`，`-Shard 58` | 715–827 |

小批、每万落盘、每万一次 EVAL 三项叠加，相对代价约三成。向量编码器独立驻留显存时为 244 组/秒（8 窗一组、512 词元、batch 48），占用 457 MB；与训练同驻时吞吐固定下降约一半，该损失与向量粒度无关。

---

## 六、已知约束

1. **语料须全片给出**。只传单片时，走完片尾剩余窗数不足一批，训练进程以零样本收尾（日志 `skipleft`、`SEG done=0`）。
2. **段耗时为 0 会中断脚本**。此时速度计算得到无穷大，`[Math]::Max` 转 Int32 抛异常，整个编排退出。`train_long.ps1` 第 1298 行起已有防御：段耗时为 0 时沿用上一段实测速度。
3. **旁路势能只在循环结束时写**。`mom.bin` 等五件调用点在 `train.cu:4525-4532`，位于训练循环之后；连跑模式下进程不退出则长时间不落盘，异常退出时只剩权重。补法是在 `AEKEEP` 的检查点分支追加一次写调用。
4. **`SegChunk` 应为 `Batch` 的整数倍**。否则结算落在批中间，产出"批均触及 0 格"的空账行。
5. **`k_run` 的共享内存不可增加**。曾加入 14.8 KB 静态数组，`shb` 升至 49,060 B，落在 `> 48 * 1024` 判定之外而未 opt-in，启动报 `invalid argument`、损失恒为 0、驻留由 2 块降为 1 块。投影与余弦须放在批末独立 kernel。
6. **向量分支未参与反向传播**。`k_embcos` 计算的余弦经 `atomicAdd` 只做累计统计，不进入梯度，隐藏状态不会因此改变；损失与不启用向量时一致。余弦按未中心化的完整向量计算（`train.cu:97-106`），投影中的偏置项与隐藏状态的公共方向都会抬高读数，该数值不能作为语义对齐度的判据。
7. **向量流不支持续跑**。`emb_stream.py` 启动时截断输出文件，重启即从头覆盖。
8. **云端 embedding 不可用**。服务端 batch 上限 10，与训练器的响应解析不兼容；额度亦已耗尽。本地改用 `paraphrase-multilingual-MiniLM-L12-v2`。

---

## 七、日志与读数

| 需要的信息 | 位置 |
| --- | --- |
| 每段速度、训练损失、留出损失、光标 | `train.log`，格式 `[n] 片x 样本数 速度 训练 留出 step off` |
| 落盘、EVAL、SENS、稀疏度、连接统计 | `detail.log` |
| 起跑装配、绑片片数、势能接续 | `stdout.txt`、`stderr.txt` |
| 演化曲线 | `train.csv` |
| 续训位置 | `state.json` 的 `cursor`、`baseStep`、`bestNats` |

`EVRAW` 行为留出 4,096 窗的逐格读数，量级 10,4xx–10,9xx；波动 ±0.2 属噪声，不作判据。

关于样本数：起跑会打印两个量，口径不同。`一片 N 样本 × M 片` 的 N 是段长，取各片可切窗数里的最大值（`train_long.ps1:419`），再乘片数，等于把每片都当成最大片，属乐观外推；`共 N 样本` 是逐片按 `(字节数 / 2 - 65) / Stride` 求和（`:685`、`:761`），是真实可训窗数。单片实测：`bpe_0000.u16` 434,931,882 B → 217,465,941 词元 → 3,397,904 窗。两者差多少取决于语料里的碎片片数，进度一律以 `train.log` 的 `off` 为准。

一个样本是一个窗，不是一条向量：窗口取 64 个词元为上下文、第 65 个为目标，`Stride 64` 时不重叠。向量样本属于另一条并行支线，八个窗合一组（`AEEMBGRP`），与本参数无对应关系。

---

## 八、产物位置

| 内容 | 位置 |
| --- | --- |
| 训练日志与检查点 | `-OutDir` 指定目录，包含 `detail.log`、`train.log`、`train.csv`、`state.json`、`ckpt_*`、`best*` |
| 语料 | `dist/corpus/`（在 `.gitignore` 内，不入版本库） |
| 起点权重 | 由调用方指定，训练不写回起点件 |
| 向量流 | 由 `tools/drive/emb_stream.py` 产出，位置由 `--out` 指定 |
| 编译入口 | `tools\build.ps1 -What train`，依赖 VS2022 BuildTools 的 `vcvars64.bat` |

---

## 九、标准层训练（gpt2 形状，CPU）

标准层与老训练器不是同一套权重。它按 gpt2 的形状落参数（256 宽、9 层、单头、上下文 64、词表 50257），
落盘只有这一套：词嵌入、位置表、每层 14 张。老切片/子核/成熟度/att 块全部不在档里。
外面再套一层容器头，自述形状、步数与段长（见 9.6）。

### 9.1 编译

一条命令编全套（分词自测、训练、生成、导出、自检）：

```powershell
.\tools\build.ps1 -What standard     # std_train / std_say / std_export / std_check
.\tools\build.ps1 -What bpe          # bpe_test
```

`build.ps1` 里的 `$stdDefs` 是这一路的口径：`-DATT_DIM=256 -DBP_VOCAB=50257 -DBP_LAYER=9
-DATT_CTX=64 -DBP_HID=1024`，与 `-Wide`（12M 那套 3328 宽）不是一回事。
`-fopenmp` 由脚本带上，去掉后 `bs_mm`/`bs_bp_mm`/输出层的并行段全部退回单线程（约 5 倍差距）。
小配置自测不用手编：`.\tools\build.ps1 -What selftest` 一条跑完落盘容器的 14 项检查
（宏是 `-DATT_DIM=8 -DBP_VOCAB=16 -DBP_LAYER=2 -DATT_CTX=4`，其余用头文件默认）。

### 9.2 训练

```powershell
.\build\std_train.exe <起点> <语料> <步数> <lr> [裁剪] [落盘间隔] [输出名] [tokenizer.json]
```

| 参数 | 位置 | 默认 | 含义 |
| --- | --- | --- | --- |
| `state` | `tools/std/std_train.c:113` | `-` | 起点权重；`-` 表示从随机初值起步 |
| `corpus` | `:114` | 必填 | `.u16` 词元流，或任意 `.txt`（走内核侧 BPE 现切） |
| `steps` | `:115` | 200 | 训练步数，一步一窗（64 词元） |
| `lr` | `:116` | 0.01 | 学习率，全局一个值 |
| `clip` | `:117` | 1.0 | 全局范数裁剪阈值 |
| `save_every` | `:118` | 0 | 每多少步落一次盘；0 表示只在末尾落 |
| `out` | `:119` | `std_out` | 输出名，末尾写成 `<out>.state` |
| `tok` | `:120` | `dist\corpus\bpe50257\tokenizer.json` | 文本语料用的分词器 |

语料判据只看扩展名：`.u16` 走原来的字节流；别的名字一律当 UTF-8 文本，读全文、用 BPE
切一遍、整篇留在内存里随机取窗（`tools/std/std_train.c:53` 判名、`:61` 切词）。
所以外部给什么格式都行：别人丢一段纯文本进来就能训，不用先自己转 `.u16`。

一步的损失是整窗交叉熵：窗里每个位置都出一题（第 i 位预测第 i+1 个词元，末位预测下一个），
损失与梯度都按窗长平均。所以一步学 64 个词元，不是一个。

实测（全尺寸、`bpe_0000.u16`、`steps 60`、`lr 0.3`、`clip 1.0`）：损失 `10.82 → 9.735466`，
60 步共 32.4 秒，**0.53 秒/步**；`OMP_NUM_THREADS` 给 8 即够，给 16 无额外收益。落盘 79,962,120 字节。

文本语料实测（`steps 200`、`lr 0.5`、`clip 1.0`、385 字节四行中英重复句）：切成 137 个词元，
损失 `10.79 → 0.267646`。

### 9.3 导出给别人用

```powershell
.\build\std_export.exe <权重.state> <导出目录> <分词器源目录>
```

`tools/std/std_export.c` 读 `.state`、导出 `model.safetensors` + `config.json`，再把 `tokenizer.json`
与 `vocab.txt` 一并复制进目录，并**按分词器里 `<|endoftext|>` 的实际编号改写 config 的 eos/bos**
（这套 BPE 的结束符是 0 号，不是词表末位的 50256；写错会让别人的生成停不下来）。

导出目录四件：`model.safetensors`（112 张量）、`config.json`、`tokenizer.json`、`vocab.txt`。

### 9.4 别人侧的验收

```powershell
python tools\compat\verify_std.py <导出目录>    # 加载 112/112、参数 19,990,528、前向逐位比对
python tools\compat\verify_tok.py  <导出目录>    # 分词往返、generate
```

前向比对要目录里有 `logits_c.bin`（C 侧同一固定上下文的末位 50257 个 float），固定上下文为
`ctx[i] = (i*37+11) % 50000`、`ctx[63] = 15496`。

实测：加载 `112/112`，无 missing/unexpected；`max|diff| 8.345e-07`、`corr 1.00000000`，
argmax 两侧同为 18762；分词 `encode/decode` 与源分词器逐 id 一致。

### 9.5 文本进、文本出

```powershell
.\build\std_say.exe <权重.state> <tokenizer.json> <文本|文本文件> [生成个数] [温度]
```

| 参数 | 位置 | 默认 | 含义 |
| --- | --- | --- | --- |
| `state` | `tools/std/std_say.c:47` | `-` | 起点权重；`-` 只用来验链路，输出是噪声 |
| `tok` | `:48` | `dist\corpus\bpe50257\tokenizer.json` | 分词器 |
| `text` | `:49` | `Hello` | 文件存在就按文件读，否则当字面句子 |
| `gen` | `:50` | 24 | 生成多少个 token |
| `temp` | `:51` | 0.0 | 0 走 argmax（可复现）；正数按温度采样，种子固定 |

流程：入参 → BPE 切 id → 最近 63 个词元贴窗末、前面补 0（这套 BPE 的 eos 就是 0 号）→
逐 token 前向取下一个 → 收齐后整段 BPE 解回文本。前向走 `bps_forward`
（`lang.c:1770`，声明在 `lang.h:188`），只前向不出梯度，logits 是未量化的 float。

实测：60 步的 `full_trained.state` 配 `"Hello, world."`，id 与 HF 一致 `[40,2388,3011,12,17575,14]`，
生成 16 个 token 输出 `Hello, world.,,,,,,,,,,,,,,,,`（60 步只学会了逗号）。
换成文本语料训 200 步的小模型，输入 `今天天气很好`（3 个 id：1997 4612 4480），输出能接上原句。

中文不要走命令行：Windows 控制台会按本地代码页转码，传进去就成乱码字节。
中文输入写进 UTF-8 文件再传文件名。

### 9.6 落盘容器（MAGIC7）

`.state` 不再是一段裸权重，前面有 96 字节的头（`lang.c` 末尾 `bp_get/bp_set` 那一段）：

| 偏移 | 字段 | 含义 |
| --- | --- | --- |
| 0 | `magic` | `0x42505254`（"BPRT"） |
| 4 | `ver` | 1 |
| 8 | `bytes` | 整个文件长度，含头与末尾 crc |
| 12 | `crc` | 权重段与成熟度段合起来的 crc32（两段都算，不含末尾这 4 字节自身） |
| 16 | `step` | 已训步数 |
| 20 | `flags` | bit0 有成熟度段，bit1 稀疏口径 |
| 24–52 | `vocab` `emb` `hid` `layer` `head` `ctx` `ff` | 形状自述 |
| 56–60 | `tail` `ch` | 尾位、通道分段（标准层都是 0） |
| 64 | `wbytes` | 权重段字节数 |
| 68–76 | `spk` `lrbase` `matbytes` `segn` | 稀疏度、学习率基准、成熟度段长、段数 |
| 80–95 | `tag` | 谱系名：这份权重基于谁。`aevum-std` = 自训；导入的件保留原来源名（如 `gpt2-768x12`） |

头后面是原来的权重段一字不动，段首仍带 `BP_MAGIC6` 与步数那 8 字节，
所以**同一段既能当容器的内胆，也能单独当老档被读**。

权重段之后是成熟度段（`flags` bit0 置位时才有，长度 = `matbytes`），最后 4 字节是
**两段合起来的 crc32**。成熟度一格一字节、与权重段同序，0 最软、255 定型。
没有成熟度段的档（老容器、老裸档）照样收：读进来后全表归零，等于"每一格都还没定型"。

为什么要这层：老的读法只判"字节数够不够"。把 768 宽的那份档改头成 256 宽、字节数不动，
它会一路读下去，得到"形状对、数值无意义"的表——静默错。现在装载先比形状，不合就打出两边数字并拒收。

实测（`build.ps1 -What selftest`，27 项全过）：写读往返权重段与成熟度段都逐字节相同；
形状/长度/crc/魔数/版本、权重段被改、成熟度段被改、成熟度段长度报花，全部被拒；
内胆单独当老档仍收，长度差一字节被拒。另有两项验行为：`m=255` 时权重一步不动、
`m=0` 时权重确实变；`adv>0` 让被推过的格从 0 涨到 1、`adv<0` 让 200 退到 100。
还有一组验谱系：指定 `gpt2-768x12` 写进头、读进再写不丢、换成别的名字照样收、
没指定过则记 `aevum-std`。

**形状管能不能加载，谱系管血统，两件事分开记。** 形状是七个数字字段加权重段长度，
不符就拒；谱系只是回答"这份权重从哪来"，所以换了名字也不拒 —— 它是给人和导出用的，
不是给加载器用的。生长之后形状会变（`grow.c` 的函数保持扩宽），那时谱系就该从
`gpt2-768x12` 换成我们自己的名字：判据不是开会定的，是导出 sha 还对不对得上官方那份。

全尺寸对拍：`build\gpt2.state`（494,810,120 B 老档）装进容器是 618,512,748 B ——
多出的 123,702,628 B = 成熟度段 123,702,528 + 头 96 + crc 4。
导出的 `model.safetensors` 仍与官方 gpt2 参照 sha256 完全相同（`0e494f0d…`）：
**成熟度段不进 HF 导出**，别人 load 到的还是那 148 个张量。

#### 9.6.1 成熟度：定型的那几格不再被推

每个权重一格字节（`bs_mat`，`BS_GTOT` 字节），更新量乘 `(255-m)/255` ——
与 `apply_act.c:201` 行为核那一套是同一个式子，不是语言侧另立一杆秤。

- `m=0` 全量更新（新长出来的行/列天然最软）
- `m=255` 这一步完全不动（定型）
- 记账（实现在 `bps_apply`）：这一批比基线好（`adv>0`）→ 被推过的格 `m+1`；
  退步（`adv<0`）→ `m>>1`，退一半，错的还改得动。基线跟得慢，千分之二（`std_train.c`）。
- "被推过"按这一批梯度非零判，与行为核 `ACT_META_TRACE` 同口径：没沾过的不记账。

为什么要它：专家路由与生长会把新东西塞进来，不设闸的话，每插一次都会把主干上已经
学好的那几格一起推走。成熟度就是那道闸 —— 用得久、吃过甜头的格自己变硬，之后谁再推
也推不动；没定型的地方照样能改。只硬不软就成了化石，所以退步要退账。

接口：`bps_apply(lr, clip, adv)`（第三参是新加的，传 0 时与改造前逐位相同）、
`bps_mat_fill(v)`（整表填值，自检与"显式定型"共用这一个口）。

### 9.7 已知边界

1. **速度只够验证，不够真训**。0.53 秒/步 × 10 万步约 15 小时。GPU 侧（`train.cu`）尚未接标准层。
2. **优化器是 SGD + 全局裁剪**，无动量、无 Adam；词嵌入与各层共用一个学习率。
3. **标准层这一路不再碰 `.u16` 转换**：训练语料可以直接给文本，生成也直接出文本（9.2 / 9.5）。
   老主链（`driver.exe --serve` 那台机器人核）仍用贪心词表匹配认字，没接 BPE。
4. `bp_std_load` 只认单文件 `model.safetensors`，未支持分片，也不读 `config.json` 做形状校验。
5. `BP_MAGIC5`（3328 宽）仍不收；`BP_MAGIC6`（裸段）仍收，长度对上即读，对不上就报两边数字。
   容器（`BP_MAGIC7`）与裸段可以互转：容器里装的就是那个裸段，剥掉 96 字节头与 4 字节 crc 即可。

### 9.8 吃别人的预训练权重（gpt2）

这一节是"接上生态"的实证：别人的权重装进来、前向跟人家一样、再用我们的训练器接着训。

1. **编译**（形状全按 gpt2，窗取 64）

```
gcc -O2 -std=c99 -fopenmp -DATT_DIM=768 -DBP_VOCAB=50257 -DBP_LAYER=12 \
    -DBP_HEAD=12 -DATT_CTX=64 -DBP_HID=1024 -Isrc/kernel/common/memoria \
    <工具>.c lang.c lang_att.c project_math.c bpe.c -lm -o <工具>
```

`BP_HEAD` 在 `lang.h`（默认 1）；`BP_FF = 4*BP_EMB` 自动变成 3072，不用另给。

2. **分词器必须是官方那份**

`dist/corpus/bpe50257/tokenizer.json` 要换成 gpt2 仓库里的 `tokenizer.json`（约 1.3 MB）。
自导出那份（约 4.2 MB）是另一套词表：切出来的 id 喂进 gpt2 的 `wte` 等于换了词，
现象是 loss 一直在 10 以上、生成全是乱码。`bpe.c` 的 merges 解析现在两种写法都认：
官方 `"左 右"` 单字符串、自导出 `["左","右"]` 二元素数组。

3. **落成我们的档**

```
std_import <放 model.safetensors 的目录> <out.state>
```

`bp_std_load` 必须报 `148/148 tensors` 才算全（gpt2 是 `12*12+4`）。

换别的模型时，权重段布局、键名映射、转不转置、位置编码怎么截，全在
[lang-import.md](lang-import.md) 一份里；这一节只是 gpt2 这一个实例的操作记录。

4. **对拍（三方）**

```
load_check <dir> [ctx.bin] [base]          # 落 <dir>/logits_c.bin
python tools/compat/check_gpt2.py <dir> gpt2
python tools/compat/np_gpt2.py <dir> "The cat sat on the mat."
```

实测 C vs transformers vs numpy 三方一致：max|diff| 6.10e-05、corr 1.0000000000、
argmax 与 top5 全同。`np_gpt2.py` 是不看 transformers 实现的手写前向，当独立裁判用。

5. **生成（纯 C 执行器）**

```
std_say <state> dist/corpus/bpe50257/tokenizer.json "The meaning of life is" 24 0.0
```

实测输出 `The meaning of life is not the same as the meaning of death.`

6. **接着训练**

```
std_train <state> <语料.txt> <步数> 0.0005 20 0 <out>
```

`lr 5e-4` + 裁剪阈值 `20` 是 124M 参数下能动的区间：60 步 loss
4.495833 → 3.793933 → 2.940049 → 2.643077。
`lr 1e-3` 会把已经训好的权重打坏（生成退化成几个词），`lr 1e-4` 基本不动。
`bps_back_step` 第 4 个参数是整窗标志（见 `tools/std/std_train.c:181` 一带），`win=1` 才是整窗交叉熵。

7. **这一节的边界**
- CPU 上 124M 参数约 3.5 秒/步；仍是 SGD + 全局范数裁剪，没有动量与 Adam。
- 窗 64：位置表只取 gpt2 的前 64 行；超出才滑窗，滑窗后位置从 0 重排，属已知偏差。
- `bp_std_load` 只读单文件 `model.safetensors`，不支持分片，不读 `config.json` 校验形状。

## 十、内核侧分词（byte-level BPE）

执行器自己吃文本、出 token id，不再依赖 `.u16` 词元流。实现只依赖内存里的
`tokenizer.json` 镜像：不读文件、不打印、不 malloc 大块以外的东西，可直接搬进内核侧。

### 10.1 文件

| 文件 | 作用 |
|---|---|
| `<memoria>/bpe.c` | 解析、预切分、合并、编码、解码 |
| `<memoria>/bpe.h` | 对外 API |
| `<memoria>/bpe_uni.h` | Unicode 15.1 字母/数字/空白区间表，脚本生成 |
| `tools/gen/gen_uni_table.py` | 重新生成 `bpe_uni.h`（换 Unicode 版本时用） |
| `<tools>/compat/check_bpe.py` | 与 HF 分词器逐 id 对拍 |

### 10.2 接口

`bpe_load(json, n)` 吃整个 `tokenizer.json` 字节；`bpe_size()` / `bpe_merges()`
返回表大小；`bpe_encode(text, len, out, cap)` 出 id 数组；`bpe_decode(ids, n, out, cap)`
回文本；`bpe_free()` 释放。编码走 GPT-2 语法预切分：缩写（`'s` `'ll` `'ve` 等）、
字母块、数字块、标点块、空白块，块内按 merges 的 rank 做全局最小优先合并。

### 10.3 编译与自测

```powershell
.\tools\build.ps1 -What bpe
```

`bpe_test <tokenizer.json>` 跑内置用例并做 encode/decode 往返；
`bpe_test <tokenizer.json> <文本文件> [ids]` 按行切并打印 id；
`bpe_test pairs <tokenizer.json>` 打印若干关键 pair 的 rank（排查表问题用）。

### 10.4 对拍

```powershell
python tools\compat\check_bpe.py <tokenizer.json> build\bpe_test.exe [N]
```

固定用例覆盖缩写、数字与小数、中文标点、日文、韩文、希腊/俄/阿/希伯来文、emoji、
连续空格与制表符，另加 N 条随机样本（默认 200）。

实测：219 条逐 id 与 HF 一致，`PASS`。

踩过的三个坑：merges 是嵌套数组且带换行缩进，元素分隔要跳过空白；arena 偏移必须用
`unsigned int`，`unsigned short` 在 400 KB 以上会溢出；合并候选的 rank 上限不能写
`0x7FFF`，GPT-2 的 5 万条 merges 里 rank 超过 32767 的合并不少，写小了这些合并不生效，
表现为 "` don`" 被切成 "` d`"+"`on`"。

### 10.5 已知边界

1. 只认 `tokenizer.json` 的 BPE model；sentencepiece（llama 系）不支持。
2. `added_tokens` 只取 vocab 内已有的特殊标记，不做额外插入。
3. 常驻内存约等于 `tokenizer.json` 的 vocab+merges 部分（数 MB），内核侧要给得出这块。
4. 已接上的是标准层这一路（训练语料可以直接给文本、生成直接出文本，见 9.2 / 9.5）；
   `driver.exe --serve` 那台老的机器人核还在用贪心词表匹配认字，没换。
