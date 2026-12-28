# 本地端点（OpenAI 兼容）

把训练产物挂成 HTTP 端点，客户端用 `openai` SDK 或 curl 就能调。

## 起

```bash
python src/kernel/common/skill/lang/serve.py --state build/gpt2_f60.state.state
python src/kernel/common/skill/lang/serve.py --state <state> --port 8080 \
    --temp 0.8 --topk 40 --max-tokens 32
```

先得有一只 `std_chat.exe`：`tools/build.ps1 -What standard -Shape gpt2`。
`serve.py` 不自己编东西，只找现成的后端。

## 路由

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/` | 自述，列出可用路由 |
| GET | `/health` | `ok` + 权重头里的步数 |
| GET | `/v1/models` | OpenAI 形状的模型列表 |
| POST | `/v1/chat/completions` | 取最后一条消息当续写起点 |
| POST | `/v1/completions` | `prompt` 续写 |

## 语义边界

- 这是**续写**模型，没做过指令微调。`/v1/chat/completions` 只取最后一条消息的
  `content`，前面几条不参与计算；被忽略的条数在响应 `_aevum.ignored_messages` 里
  报出来，不假装有对话记忆。
- 窗口 64 token。prompt 或累积上下文超了，就从头部丢，保留末尾。
- `stream` 没实现：请求带 `stream: true` 直接返回 400，不让它假装在流。
- 温度与 top-k 在 `std_chat` 启动时定死，请求里的 `temperature` 不生效；
  服务端实际在用的值在响应 `_aevum` 里。
- 后端是单进程一问一答的 stdin/stdout 协议，一次只能算一个请求。HTTP 层能接住
  并发连接，但生成是一根一根排队的。

## 用 openai SDK

```python
from openai import OpenAI

c = OpenAI(base_url="http://127.0.0.1:8080/v1", api_key="not-needed")
r = c.chat.completions.create(
    model="aevum-gpt2-finetuned",
    messages=[{"role": "user", "content": "The meaning of life is"}],
    max_tokens=16,
)
print(r.choices[0].message.content, r.choices[0].finish_reason, r.usage)
```

## curl

```bash
curl -s http://127.0.0.1:8080/health

curl -s -X POST http://127.0.0.1:8080/v1/completions \
  -H "Content-Type: application/json" \
  -d '{"prompt":"The cat sat on the mat.","max_tokens":16}'
```

## 为什么这一层这么薄

C 侧只提供"给一串 id，回一个 id"的常驻协议（`tools/std_chat.c`）。HTTP、JSON、
OpenAI 的字段形状全在 `serve.py` 里做：换协议格式不碰内核，换内核不碰这里。
以后渲染引擎接进来，也是同一条路——内核出数据，这一层出接口。
