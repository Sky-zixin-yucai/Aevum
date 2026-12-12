# gram —— 文法数据的生成

`grammar\` 整个目录不进版本库：`zh.auto` 是十几万行的统计产物，换台机器就没有。
但 `driver --gram` 启动时要读它。所以把"怎么做出来的"留在这里，现场生成。

## 一条命令

```powershell
.\tools\build.ps1 -What gram
```

它会：把手写三件拷进 `grammar\`，再跑 `gen_auto.py` 统计出 `grammar\zh.auto`。

## 目录

| 路径 | 是什么 | 进库吗 |
| --- | --- | --- |
| `src\zh.bnf` | 句内结构骨架，41 条产生式，不认识汉字 | 进 |
| `src\zh.lex` | 手写词表：`词<Tab>词类`，一条一行 | 进 |
| `src\zh.force` | 人工特批：`字<Tab>词类`，优先级最高 | 进 |
| `gen_auto.py` | 从词性词典统计字级表 | 进 |
| `grammar\zh.auto` | 统计产物：`字<Tab>类[,类]` | 不进 |

## 默认输入

`gen_auto.py` 要一份带词性的词典（每行 `词 词频 词性`）。不给 `--dict` 时依次试：

1. 环境变量 `JIEBA_DICT` 指向的路径；
2. `pip install jieba` 后包内自带的 `dict.txt`（约 5 MB、34.9 万条）。

两者都没有就报错停下，不会凭空编一份表。

```powershell
python tools\gram\gen_auto.py --dict <词性词典> --out grammar\zh.auto
```

`--min` 是字频门槛（默认 3000），`--top` 是一个字最多归几个类（默认 3，相差不到 15% 的才算并列）。
`--min 1` 拿到 6922 个字，也就是 jieba 词典里出现过的全部汉字；门槛抬高会只剩常用字。

## 口径

字级表只回答"这个字**可能**属于哪几类"，不回答"这次它是什么"。
一次说出来的字到底合不合文法，由 `gramlib.c` 的 Earley 按 `zh.bnf` 现场判。
所以这里宽一点没关系，宽了多给几条路，窄了会把好句子判死。

词性的首字母映射到词类（`n`→`%N`、`v`→`%V`、`a`→`%ADJ`……），
统计分不出来的少数词（否定、情态、指示、标点）由脚本里的 `EXACT` 表和 `zh.force` 点名。

## 改了要重起

`driver` 只在启动时载入 `grammar\`，改完不重启不生效：

```powershell
node tools\drive\server.js 8090 --driver --state dist\weights\bpe50257.state --think --lang --gram
```
