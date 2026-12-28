"""Model —— 这个库唯一的实质对象：一份权重 + 一个后端进程。

语义：这是续写模型，没做过指令微调，所以 `chat()` 只取最后一条消息当续写起点。
`temperature` / `top_k` / 窗口在加载权重时定死，之后不会因单次调用改变——要换就
重新 `Model(...)`。
"""

from __future__ import annotations

import threading
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Iterable, Sequence

from . import _core

_k = _core.load()

read_head = _k.read_head
resolve_main = _k.resolve_main
guess_exe = _k._guess_exe
find_corpus_file = _k._find_corpus_file
Engine = _k.Engine
Decoder = _k.Decoder


@dataclass
class Completion:
    """一次生成的结果。字段名与 OpenAI 的 usage / finish_reason 对齐，省得再换算。"""

    text: str
    finish_reason: str          # "length"（到上限）或 "stop"（吐了结束符）
    prompt_tokens: int
    completion_tokens: int
    ms: int
    extra: dict = field(default_factory=dict)

    def __str__(self) -> str:
        return self.text


def _flat(x) -> str:
    """content 可能是 str，也可能是 [{"type": "text", "text": ...}] 这类分段。"""
    if isinstance(x, str):
        return x
    if isinstance(x, list):
        out = []
        for p in x:
            if isinstance(p, str):
                out.append(p)
            elif isinstance(p, dict) and isinstance(p.get("text"), str):
                out.append(p["text"])
        return "".join(out)
    return ""


class Model:
    """一份权重。用 `with Model(...) as m:` 或手动 `close()`。"""

    def __init__(
        self,
        state: str | Path,
        *,
        exe: str | Path | None = None,
        tokenizer: str | Path | None = None,
        vocab: str | Path | None = None,
        context: int = 64,
        temperature: float = 0.8,
        top_k: int = 40,
        name: str = "aevum-gpt2-finetuned",
    ) -> None:
        from tokenizers import Tokenizer

        self.state = Path(state)
        if not self.state.is_file():
            raise FileNotFoundError(f"权重不存在：{self.state}")

        tok_path = Path(tokenizer) if tokenizer else self.state.with_name("tokenizer.json")
        if not tok_path.is_file():
            tok_path = find_corpus_file("tokenizer.json")
        vocab_path = Path(vocab) if vocab else self.state.with_name("vocab.txt")
        if not vocab_path.is_file():
            vocab_path = find_corpus_file("vocab.txt")
        if not tok_path or not vocab_path:
            raise FileNotFoundError(
                "找不到 tokenizer.json / vocab.txt，请用 tokenizer= / vocab= 指定"
            )

        head = read_head(self.state)
        self.kind = head["kind"] if head else "mcpk"
        self.main, self.main_reason = resolve_main(self.state, self.kind)

        exes = [Path(exe)] if exe else guess_exe(self.kind)
        if not exes:
            raise FileNotFoundError(
                "找不到后端 exe（新档要 std_chat*.exe 等），请用 exe= 指定"
            )

        self.context = int(context)
        self.temperature = float(temperature)
        self.top_k = int(top_k)
        self.name = str(name)

        self._lock = threading.Lock()
        self._engine = Engine(exes, self.temperature, self.top_k, self.kind)
        if not self._engine.ensure(self.main):
            raise RuntimeError(f"权重读不进来：{self.main}")

        self._tokenizer = Tokenizer.from_file(str(tok_path))
        self._vocab_path = str(vocab_path)
        self._closed = False

    # ---------------------------------------------------------------- 元信息

    @property
    def info(self) -> dict:
        head = read_head(self.state)
        return {
            "name": self.name,
            "state": str(self.state),
            "kind": self.kind,
            "steps": head["steps"] if head else None,
            "context": self.context,
            "temperature": self.temperature,
            "top_k": self.top_k,
            "semantics": "continuation",
        }

    # ------------------------------------------------------------------ 生成

    def generate(self, prompt: str, max_tokens: int = 32) -> Completion:
        """从 prompt 往后续写，最多 max_tokens 个 token。空 prompt 从 <|endoftext|> 起。"""
        if self._closed:
            raise RuntimeError("这个 Model 已经 close 了")
        max_tokens = max(1, min(int(max_tokens), 512))
        prompt = prompt or ""

        t0 = time.time()
        with self._lock:
            # 每轮重新解析一次：权重被替换成新文件时不用重启。
            main_now, _ = resolve_main(self.state, self.kind)
            if not self._engine.ensure(main_now):
                raise RuntimeError("后端进程不可用，权重可能被替换或删除")

            ids = self._tokenizer.encode(prompt).ids
            prompt_tokens = len(ids)
            if not ids:
                ids = [50256]

            dec = Decoder(self._vocab_path)
            pieces: list[str] = []
            made = 0
            finish = "length"
            for _ in range(max_tokens):
                t = self._engine.forward(ids)
                if t == 0:                  # <|endoftext|>
                    finish = "stop"
                    break
                ids.append(t)
                if len(ids) > self.context:
                    ids = ids[-self.context:]
                made += 1
                s = dec.feed(t)
                if s:
                    pieces.append(s)
            if dec.buf:
                pieces.append(dec.buf.decode("utf-8", errors="replace"))

        return Completion(
            text="".join(pieces),
            finish_reason=finish,
            prompt_tokens=prompt_tokens,
            completion_tokens=made,
            ms=int((time.time() - t0) * 1000),
        )

    def chat(self, messages: Sequence[dict] | Iterable[dict], max_tokens: int = 32) -> Completion:
        """OpenAI 形状的消息列表。只取最后一条的 content 作起点，前面的不参与计算。

        `extra["ignored_messages"]` 报出被忽略的条数——这是续写模型的事实，不藏。
        """
        msgs = list(messages)
        if not msgs:
            raise ValueError("messages 不能为空")
        last = msgs[-1] if isinstance(msgs[-1], dict) else {}
        prompt = _flat(last.get("content"))
        if not prompt:
            raise ValueError("最后一条消息没有可续写的内容")
        c = self.generate(prompt, max_tokens=max_tokens)
        c.extra["ignored_messages"] = max(0, len(msgs) - 1)
        return c

    # ---------------------------------------------------------------- 生命周期

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        try:
            self._engine.close()
        except Exception:                   # noqa: BLE001 —— close 失败不该盖住调用方的错
            pass

    def __enter__(self) -> "Model":
        return self

    def __exit__(self, *exc) -> None:
        self.close()
