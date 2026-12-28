"""aevum_llm —— Aevum 语言模型推理的对外库。

    from aevum_llm import Model

    with Model("build/_st3.state") as m:
        print(m.generate("The cat sat on", max_tokens=16).text)
        print(m.chat([{"role": "user", "content": "Once upon a time"}]).text)

HTTP（OpenAI 形状）是同一份东西的另一种承载：`from aevum_llm import serve`。

边界（写在这里，不藏）：
- 续写模型，没有指令微调；`chat()` 只取最后一条消息。
- 温度 / top-k / 窗口在 `Model(...)` 时定死。
- 不复制推理实现，推理与后端进程管理在仓库内核的 `chat_talk.py` 里；所以这个库
  要在仓库树里用。
"""

from .model import Completion, Model
from .server import ROUTES, serve

__version__ = "0.1.0"
__all__ = ["Model", "Completion", "serve", "ROUTES", "__version__"]
