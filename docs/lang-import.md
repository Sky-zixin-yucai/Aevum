# 把外部模型落成我们的容器（BPRT）

这份文件只回答一件事：拿到别人的权重，怎么变成 `bp_set` 能吃的 `.state`。
它不解释为什么要容器（那是 [weights-family.md](weights-family.md) 与
[train-runbook.md](train-runbook.md) 9.6 的事），也不讲怎么训。

路径占位：`<repo>` = 仓库根，`<state>` = 落盘产物，`<srcdir>` = 放
`model.safetensors` 的目录。文中出现的 `768/12/12` 只是 gpt2 这一档的实测值，
不是规则。

## 一、先判能不能装：形状是门，不是文件头

`bp_set` 拿头里的七个数和权重段长度去比**当前这份二进制的编译期形状**，任一不符就拒
（`lang.c:6520-6565`）。所以"换一个模型"等于"给 `shape.h` 加一档表位、重编"，
不是把文件头改一改。

| 字段 | 取法 | gpt2 档 |
| --- | --- | --- |
| `vocab` | 词表项数 | 50257 |
| `emb` | 隐藏宽度 D | 768 |
| `hid` | `BP_HID`，器官读出宽度 | 1024 |
| `layer` | 层数 | 12 |
| `head` | 注意力头数 | 12 |
| `ctx` | 窗长 | 64 |
| `ff` | 前馈宽度 FF | 3072（`4*emb`） |

先确认目标档已经在 `shape.h` 的十二项表里，再谈映射。没这一档，后面全是白做。

## 二、权重段的确切布局

长度（`lang.c:6259-6269`）：

```
bp_wsize() = 8 + 4*(vocab*emb) + 4*BS_WSTD + 4*(ctx*emb)
```

那 `8` 是 **魔数 4 字节 + 步数 4 字节**——步数是 `u32`，不是 `u64`。按 8 字节写步数
会多出 4 字节，`bp_set` 报"权重段 N B，这一版要 N+4 B"。这是本轮实际踩到的坑。

段的顺序固定（`bp_get` 的写入序）：

```
wte | [ln1w ln1b wqkv bqkv bo wo ln2w ln2b wf1 bf1 wf2 bf2] × layer | lnfw | lnfb | wpe
```

单层内部十二段的次序与宽度（`lang_dev.h:306-323`）：

| # | 槽 | 宽度 | 说明 |
| --- | --- | --- | --- |
| 1 | `ln1w` | D | 注意力前 LayerNorm 的 scale |
| 2 | `ln1b` | D | 同上的 bias |
| 3 | `wqkv` | D × 3D | q、k、v 合并一行 |
| 4 | `bqkv` | 3D | 同上 bias |
| 5 | `bo` | D | 注意力输出投影的 **bias** |
| 6 | `wo` | D × D | 注意力输出投影的 **权重** |
| 7 | `ln2w` | D | FF 前 LayerNorm 的 scale |
| 8 | `ln2b` | D | 同上的 bias |
| 9 | `wf1` | D × FF | FF 第一层权重 |
| 10 | `bf1` | FF | 同上 bias |
| 11 | `wf2` | FF × D | FF 第二层权重 |
| 12 | `bf2` | D | 同上 bias |

两个容易写反的地方：**`bo` 在 `wo` 之前**（bias 在前），而且只有注意力输出这一处是
bias 先于 weight；其余都是 weight 先于 bias。

## 三、外部键名怎么对

gpt2（HF 的 `model.safetensors`，键无 `transformer.` 前缀）是一一对应、**不转置**：

| 外部 | 容器 | 形状 |
| --- | --- | --- |
| `wte.weight` | `wte` | [50257, 768] |
| `wpe.weight` | `wpe` | 只取前 `ctx` 行 |
| `ln_f.weight` / `ln_f.bias` | `lnfw` / `lnfb` | [768] |
| `h.N.ln_1.weight` / `.bias` | `ln1w` / `ln1b` | [768] |
| `h.N.ln_2.weight` / `.bias` | `ln2w` / `ln2b` | [768] |
| `h.N.attn.c_attn.weight` | `wqkv` | [768, 2304] |
| `h.N.attn.c_attn.bias` | `bqkv` | [2304] |
| `h.N.attn.c_proj.weight` | `wo` | [768, 768] |
| `h.N.attn.c_proj.bias` | `bo` | [768] |
| `h.N.mlp.c_fc.weight` | `wf1` | [768, 3072] |
| `h.N.mlp.c_fc.bias` | `bf1` | [3072] |
| `h.N.mlp.c_proj.weight` | `wf2` | [3072, 768] |
| `h.N.mlp.c_proj.bias` | `bf2` | [768] |

`h.N.attn.bias`（因果遮罩 `[1,1,1024,1024]`）**容器不存**，前向里自己生成。

不转置的原因是 gpt2 用 Conv1D，它的权重本来就是 `[in, out]`，与容器的 `[kw, ow]`
行主序一致。**换别的模型必须先判这一条**：PyTorch `nn.Linear` 存的是 `[out, in]`，
直接拷进去会得到一个"形状对、数值全错"的表——`bp_set` 拦不住，因为长度没变。

判据二选一：

- 看原作者的前向是 `x @ W`（`[in,out]`，不转置）还是 `W @ x`（`[out,in]`，要转置）；
- 或者比形状：外部张量第二维等于目标槽的 `ow` 就不转置，等于 `kw` 就要转。

## 四、位置编码

`wpe` 只取前 `ctx` 行。gpt2 原表 1024 行，我们 `BP_CTX=64`，**丢了 960 行**。
要更长上下文，先改 `shape.h` 的 ctx 表位并重编，再决定是重训这几百行还是换 RoPE/ALiBi。
这一步不在导入器里做。

## 五、词表是器官，不进权重段

容器不存词表。词表是旁注器官，文件名是 `<id>.state.vocab`，跟主件并列放：

```
gpt2.state
gpt2.state.vocab
```

名字由 `mem_vocab()`（`base_family.h`）从主件名派生，别处不许手写拼接。工具侧对应的位置参数给 `-`，就从主件旁边找这份 `.vocab`，找不到才退回 `dist` 下那份默认词表——所以换词表只动这一个文件，主件一个字节都不用改。

当前 gpt2 这一档用的是"GPT-2 前 256 + 中文扩充 50000"（约 4.06 MB）：
`id 0..256` 与官方一致，`257..50256` 与官方全部 50000 处不同。
含义是 `wte` 后 50000 行与 gpt2 原权重的语义不对应，要靠续训学出来；12 层与
`ln_f` 不受影响。

要跟官方 gpt2 做数值对拍（`tools/compat/check_gpt2.py` 那种），必须换回官方
1.3 MB 那份词表，否则切出来的 id 喂进 `wte` 等于换了词，现象是 loss 一直在 10 以上。

## 六、两条生成路径

**A. 官方路径**（推荐，头与 crc 由代码自己算）

```
std_import <srcdir> <state>
```

它走 `bp_std_load` → `bp_get`（`tools/std/std_import.c`），成功时打印
`bp_std load: N/N tensors`。N 必须等于"`layer*12 + 4`"，gpt2 是 148。

**必须用当前源码重编这个 exe。** 旧版 `bp_get` 不写 96 字节头，产物是
`BP_MAGIC6` 裸档（少了 100 字节），不是容器；现象是头里 `magic=0x42505253`、
`bytes` 字段是权重段里的浮点数据。

**B. 脚本路径**（换模型时用）

```
python <repo>/tools/state/gpt2_to_state.py                    # 默认 gpt2 与默认路径
python <repo>/tools/state/gpt2_to_state.py <架构> <srcdir> <out.state>
```

在仓库根跑。拼装逻辑与架构无关，架构知识全在文件头的 `SPEC` 表里，一张表四项：

| 表项 | 内容 |
| --- | --- |
| `shape` | `V D H L FF CTX HID` 七个数 |
| `tag` | 写进头 80–95 的谱系名 |
| `layer_fmt` | 层键前缀，`h.%d.` 这种 |
| `pre` / `layer` / `post` | 三段各自的 `(键名后缀, 截断到 ctx, 转置)` |

三段次序与 `bp_get` 一致：`pre` → `layer × L` → `post`。**换架构 = 加一张表**，
不动拼装代码。表与形状不一致时脚本会自己拦住：权重段字节数不等于
`8 + 4·(V·D + L·lflt + D·2 + CTX·D)` 就报"表与形状不一致"并删掉半成品。

这条路的好处是每一步都能对着第二节的表核，而且改映射不用重编译。

**C. 散件往返**（要单独重做某一段时用）

```
python <repo>/tools/state/state_parts.py split <state> <dir>
python <repo>/tools/state/state_parts.py merge <dir> <out.state>
```

按容器段拆成 `layer + 4` 个文件：`wte.bin`、`l00.bin … l11.bin`、`lnfw.bin`、
`lnfb.bin`、`wpe.bin`，外加 `manifest.json` 记形状、段序、各段字节数、`tag` 与 `step`。
层内不再拆——十二段拼起来才是"一层"，单拿一个 `wqkv` 没有可读的意义，要改就整层替换。

存在的理由：一步拼出来的容器是黑盒。`wte` 后 50000 行与 gpt2 原权重语义不对应，
要重新初始化时，只需替换 `wte.bin` 里 `257*768*4` 之后的那段，再 `merge` 回去，
头和 crc 由工具重算，其余 15 段一个字节都不动。

实测：`split` 后 `merge` 回来与原文件逐字节相同（SHA256 一致），`bp_set` 仍返回 1。
manifest 里的段合计与头里的 `wbytes - 8` 不符时，`split` 与 `merge` 两端都直接拒。

## 七、验收

```
state_peek <state>
```

要看到三样：`magic 0x42505254`、`bp_set 1（接受）`、`wte[0..3]` 是真实数值而不是全零。
`state_peek` 只调 `bp_set`，不走 `bp_forward` 那套 12M 拓扑，所以跨档也不会崩
（`std_check` 会崩，它吃的是老路径）。

装载过了不等于前向对，还要一次真前向：`std_say` 或 `std_train` 走一步。

## 八、已知边界

1. `bp_std_load` 只认单文件 `model.safetensors`，不支持分片，不读 `config.json` 做形状校验。
   `config.json` 缺了也能导，形状全靠编译期表。
2. 导入时成熟度段不写（`matbytes=0`），加载后由 `bp_set` 按全零起步，等于每一格最软。
3. 头的 `tag` 记来源谱系（不足 16 字节补 0）。它只回答"从哪来"，不参与加载判定。
4. 导出回 HF 时成熟度段不进 `model.safetensors`，别人 load 到的仍只有那些张量。
5. 层内排布只存在于 host 侧的加载器里。GPU 侧（`train.cu`）只有通用形状，不认
   `c_attn`/`c_proj` 这类名字——别把映射写进 cu。
