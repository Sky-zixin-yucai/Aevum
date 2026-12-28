# llm —— 语言模型推理的库

一份权重 → 一个 `Model` 对象 → 可编程的 `generate` / `chat`。HTTP（OpenAI 形状）是
同一份东西的另一种承载，不是它的主体。

```python
from aevum_llm import Model

with Model("<权重>.state") as m:
    print(m.generate("The cat sat on", max_tokens=16).text)
    print(m.chat([{"role": "user", "content": "Once upon a time"}]).text)
```

本目录按包安装即可：`pip install -e services/llm`（或把本目录放进 `sys.path`）。

## 接口

### `Model(state, *, exe=None, tokenizer=None, vocab=None, context=64, temperature=0.8, top_k=40, name="aevum-gpt2-finetuned")`

加载一份权重。构造时拉起一个常驻 `std_chat` 后端进程；`close()` 收掉它。

| 字段 | 类型 | 说明 |
|---|---|---|
| `state` | `Path` | 权重文件 |
| `kind` | `str` | 从权重头读出的形状档（如 `std`） |
| `main_reason` | `str` | 权重是怎么被认出来的（给人看的，便于核对） |
| `context` / `temperature` / `top_k` / `name` | | 构造时定死 |
| `info` | `dict` | 上面这些 + `steps`（权重头里的训练步数）+ `semantics` |

`tokenizer` / `vocab` 不给就在权重同目录找 `tokenizer.json` / `vocab.txt`，再退化到
`dist/corpus` 下的唯一一份。`exe` 不给就按 `kind` 自动挑 `std_chat*.exe`。

### `generate(prompt: str, max_tokens: int = 32) -> Completion`

从 `prompt` 往后续写。空 prompt 从 `<|endoftext|>` 起。`max_tokens` 钳在 1..512。
每轮调用会重新解析权重路径，所以替换 `.state` 不必重启。

### `chat(messages, max_tokens: int = 32) -> Completion`

OpenAI 形状的消息列表。**只取最后一条的 `content` 当起点**，前面的不参与计算，条数
报在 `Completion.extra["ignored_messages"]`。`messages` 为空或末条无内容抛 `ValueError`。

### `Completion`

| 字段 | 说明 |
|---|---|
| `text` | 生成的文本 |
| `finish_reason` | `length`（到上限）或 `stop`（吐了结束符） |
| `prompt_tokens` / `completion_tokens` | 与 OpenAI 的 usage 同名同义 |
| `ms` | 生成耗时 |
| `extra` | 目前只有 `ignored_messages` |

`str(c)` 等于 `c.text`。`Model` 支持 `with`；`close()` 之后再调 `generate` 抛
`RuntimeError`。

## 命令行

```bash
python -m aevum_llm --state <权重> --prompt "The cat sat on" --max-tokens 8   # 一次性
python -m aevum_llm --state <权重> --port 8080                                # 起 HTTP
python services/llm/serve.py --state <权重> --port 8080                        # 旧入口，等价
```

参数：`--state` 必给；`--exe` / `--tokenizer`（别名 `--tok`）/ `--vocab` 不给就自动找；
`--context`（`--ctx`）、`--temperature`（`--temp`）、`--top-k`（`--topk`）、
`--max-tokens`、`--model`、`--host`、`--port`。

## HTTP 承载

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/` | 自述，列出路由 |
| GET | `/health` | `ok` + 权重头里的训练步数 |
| GET | `/v1/models` | OpenAI 形状的模型列表 |
| POST | `/v1/chat/completions` | 取最后一条消息当续写起点 |
| POST | `/v1/completions` | `prompt` 续写 |

响应带一个非标准的 `_aevum` 字段（OpenAI 客户端会忽略），写明实际在用的上下文、
温度、top-k、耗时、被忽略的消息条数。

## 边界

- **续写，不是问答。** 没做指令微调，`chat()` 只取最后一条消息。
- **窗口 64 token。** 超了从头部丢，保留末尾。
- **`stream` 未实现。** 带 `stream: true` 直接 400，不假装在流式。
- **温度固定。** 在构造 `Model` 时定死，单次调用改不了。
- **单请求串行。** 后端是一问一答的 stdin/stdout 协议，生成排队。
- **不复制推理实现。** 推理与后端进程管理在仓库内核的 `chat_talk.py` 里，本库只是
  一层可编程的外壳；所以它要在仓库树里用。

## 实测

Windows / i5-14600K / 无 GPU 参与，权重 `_st3.state`（12 层 768 宽 / 50257 词表 /
64 窗口 / 第 3 步）：

| 检查项 | 结果 |
|---|---|
| `Model(...)` 到可用 | 1878 ms（含拉起后端进程与载权重） |
| `m.info` | `kind std`、`steps 3`、`context 64`、`temperature 0.8`、`top_k 40` |
| `m.generate("The cat sat on", 12)` | `' the couch, looking at the books and the books. He'`，finish `length`，prompt 4 / completion 12 |
| `m.chat([system, user])` | `' one side of the sofa, listening to'`，`ignored_messages 1` |
| `m.chat([])` | `ValueError` |
| `close()` 后再 `generate` | `RuntimeError` |
| 命令行一次性（8 token） | `' the couch, looking at the books and'`，13531 ms |
| `GET /health` | `{"ok":true,"model":"aevum-gpt2-finetuned","steps":3,...}` |
| `POST /v1/completions`（6 token） | `' the couch, looking at the'`，usage 4/6，3486 ms |
| 官方 `openai` SDK（3.11.0） | `chat.completions.create` 直接通，拿到 `', you would need to have'`，finish `length` |
| `stream: true` | 400 `invalid_request_error` |

速度与机器负载强相关：同一台机上还跑着渲染页与其它常驻服务时，实测到过
约 1.7 s/token；负载降下来后是 580 ms/token 这个量级。上限由 64 窗口的全前向
单线程决定。

## 怎么换模型

`state` 指到新的 `.state` 就行，不用改代码。窗口与形状必须是这只 `std_chat.exe`
编译时的形状（gpt2 档是 768/12/12/50257/64）；形状不对在启动时报"拒绝"，不会静默
算错。
