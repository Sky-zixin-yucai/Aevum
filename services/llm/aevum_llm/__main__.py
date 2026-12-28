"""命令行入口。

    python -m aevum_llm --state <权重> --prompt "The cat sat on" --max-tokens 16
    python -m aevum_llm --state <权重> --port 8080

给 --prompt 就一次性生成后退出；不给就起 HTTP 服务。
"""

from __future__ import annotations

import argparse
import sys

from .model import Model
from .server import serve


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        prog="aevum-llm",
        description="Aevum 语言模型推理：一次性续写，或起一个 OpenAI 形状的端点",
    )
    ap.add_argument("--state", required=True, help="权重 .state")
    ap.add_argument("--exe", default=None, help="std_chat 可执行文件；不给就按规模挑")
    ap.add_argument("--tokenizer", "--tok", dest="tokenizer", default=None, help="tokenizer.json")
    ap.add_argument("--vocab", default=None, help="vocab.txt")
    ap.add_argument("--context", "--ctx", dest="context", type=int, default=64,
                    help="窗口，默认 64")
    ap.add_argument("--temperature", "--temp", dest="temperature", type=float, default=0.8)
    ap.add_argument("--top-k", "--topk", dest="top_k", type=int, default=40)
    ap.add_argument("--max-tokens", dest="max_tokens", type=int, default=32,
                    help="单次续写上限")
    ap.add_argument("--model", default="aevum-gpt2-finetuned", help="对外报的模型名")
    ap.add_argument("--prompt", default=None, help="给了就一次性生成后退出")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8080)
    return ap


def main(argv: list[str] | None = None) -> int:
    a = build_parser().parse_args(argv)

    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:                   # noqa: BLE001
            pass

    m = Model(
        a.state,
        exe=a.exe,
        tokenizer=a.tokenizer,
        vocab=a.vocab,
        context=a.context,
        temperature=a.temperature,
        top_k=a.top_k,
        name=a.model,
    )
    print(f"[权重] {m.state} → {m.main_reason}", file=sys.stderr)
    print(f"[参数] 温度 {m.temperature} / top-k {m.top_k} / 窗口 {m.context} / 名字 {m.name}",
          file=sys.stderr)

    try:
        if a.prompt is not None:
            c = m.generate(a.prompt, max_tokens=a.max_tokens)
            sys.stdout.write(c.text + "\n")
            print(f"[结果] {c.finish_reason} · prompt {c.prompt_tokens} · "
                  f"completion {c.completion_tokens} · {c.ms} ms", file=sys.stderr)
            return 0
        serve(m, a.host, a.port)
        return 0
    finally:
        m.close()


if __name__ == "__main__":
    sys.exit(main())
