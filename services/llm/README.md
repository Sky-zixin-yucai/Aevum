# llm —— 语言模型推理端点

按 OpenAI 的形状把训练出来的权重挂成 HTTP 端点。外部客户端（`openai` SDK、
Chatbox、LobeChat、Dify、Agent 框架）填一个 `base_url` 就能连。

## 起

```bash
# 先有一只 gpt2 形状的 std_chat.exe
tools/build.ps1 -What standard -Shape gpt2

python services/llm/serve.py --state build/gpt2_f60.state.state
python services/llm/serve.py --state <state> --port 8080 --temp 0.8 --topk 40 --max-tokens 32
```

参数：`--state` 必给；`--exe` 不给就按规模自动挑；`--tok` / `--vocab` 不给就在
权重同目录或 `dist/corpus` 下找唯一一份。

## 接口

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/` | 自述，列出可用路由 |
| GET | `/health` | `ok` + 权重头里的训练步数 |
| GET | `/v1/models` | OpenAI 形状的模型列表 |
| POST | `/v1/chat/completions` | 取最后一条消息当续写起点 |
| POST | `/v1/completions` | `prompt` 续写 |

响应里带一个非标准的 `_aevum` 字段（OpenAI 客户端会忽略它），写明服务端实际在用的
上下文、温度、top-k、耗时、被忽略的消息条数。

## 边界

- **续写，不是问答。** 没做指令微调。`/v1/chat/completions` 只取最后一条消息的
  `content`，前面几条不参与计算，条数在 `_aevum.ignored_messages` 里报出来。
- **窗口 64 token。** 超了从头部丢，保留末尾。
- **`stream` 未实现。** 请求带 `stream: true` 直接 400，不假装在流式。
- **温度固定。** 在 `std_chat` 启动时定死，请求里的 `temperature` 不生效。
- **单请求串行。** 后端是一问一答的 stdin/stdout 协议，生成一根一根排队。

## 实测

Windows / i5-14600K / 无 GPU，权重 `build/gpt2_f60.state.state`（12 层 768 宽，50257 词表）：

| 项 | 结果 |
|---|---|
| `/health` | `{"ok":true,"steps":3,...}`（修 step 计数后的产物） |
| `/v1/chat/completions` | `" the beginning of the beginning, …"`，finish `length`，usage 5/20 |
| `/v1/completions` | `" A small, but thought provoking, voice grew out of the conversations the five had"` |
| 官方 `openai` SDK | 不改一行连上，拿到 `ChatCompletion` 对象 |
| `stream:true` | 400 `invalid_request_error` |
| 速度 | 约 380 ms/token（64 窗口全前向，单线程） |

## 怎么换模型

换权重不用改代码：`--state` 指到新的 `.state` 就行。窗口与形状必须是这只
`std_chat.exe` 编译时的形状（gpt2 档是 768/12/12/50257/64），形状不对会在启动时报
"拒绝"，不会静默算错。
