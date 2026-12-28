"""OpenAI 形状的 HTTP 承载。

这一层只做协议转换：把 HTTP 请求翻成 `Model` 的一次调用，把结果翻成 OpenAI 的
响应体。`stream` 没实现——内核的 std_chat 是一问一答，逐 token 回吐要改它的写出
方式，现在如实回 400，不假装支持。
"""

from __future__ import annotations

import json
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from .model import Completion, Model, _flat

ROUTES = [
    "GET /health",
    "GET /v1/models",
    "POST /v1/chat/completions",
    "POST /v1/completions",
]


class _Handler(BaseHTTPRequestHandler):
    server_version = "aevum-openai/0.1"

    model: Model = None                       # 由 make_handler 注入

    # ------------------------------------------------------------ 写出

    def _json(self, code: int, obj: dict) -> None:
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        self.wfile.write(body)

    def _err(self, code: int, msg: str, kind: str = "invalid_request_error") -> None:
        self._json(code, {"error": {"message": msg, "type": kind}})

    def _body(self):
        n = int(self.headers.get("Content-Length") or 0)
        if n <= 0:
            return None
        try:
            return json.loads(self.rfile.read(n).decode("utf-8"))
        except (ValueError, UnicodeDecodeError):
            return None

    def _meta(self, extra: dict | None = None) -> dict:
        i = self.model.info
        m = {
            "model": i["name"],
            "context": i["context"],
            "temperature": i["temperature"],
            "top_k": i["top_k"],
            "semantics": i["semantics"],
        }
        if extra:
            m.update(extra)
        return m

    # ------------------------------------------------------------ 路由

    def do_OPTIONS(self) -> None:
        self.send_response(204)
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Headers", "content-type, authorization")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.end_headers()

    def do_GET(self) -> None:
        p = self.path.split("?")[0].rstrip("/") or "/"
        if p == "/health":
            i = self.model.info
            self._json(200, {"ok": True, "model": i["name"], "steps": i["steps"],
                             "_aevum": self._meta()})
        elif p == "/v1/models":
            self._json(200, {"object": "list", "data": [{
                "id": self.model.name, "object": "model",
                "created": int(self.model.state.stat().st_mtime),
                "owned_by": "aevum"}]})
        elif p == "/":
            self._json(200, {
                "service": "aevum openai-compatible endpoint",
                "routes": ROUTES,
                "note": "续写模型；/v1/chat/completions 只取最后一条消息当起点",
                "_aevum": self._meta(),
            })
        else:
            self._err(404, f"没有这个路由：{p}", "not_found")

    def do_POST(self) -> None:
        p = self.path.split("?")[0].rstrip("/")
        if p not in ("/v1/chat/completions", "/v1/completions"):
            return self._err(404, f"没有这个路由：{p}", "not_found")

        b = self._body()
        if not isinstance(b, dict):
            return self._err(400, "请求体不是合法 JSON 对象")
        if b.get("stream"):
            return self._err(400, "stream 没实现；请置 false。要流式得让 std_chat 逐 token "
                                  "回吐并改这里的写出方式")

        max_tokens = b.get("max_tokens") or b.get("max_completion_tokens") or 32
        try:
            max_tokens = max(1, min(int(max_tokens), 512))
        except (TypeError, ValueError):
            return self._err(400, "max_tokens 不是整数")

        t0 = time.time()
        try:
            if p == "/v1/chat/completions":
                msgs = b.get("messages")
                if not isinstance(msgs, list) or not msgs:
                    return self._err(400, "messages 必须是非空数组")
                c: Completion = self.model.chat(msgs, max_tokens=max_tokens)
            else:
                pr = b.get("prompt")
                if isinstance(pr, list):
                    pr = pr[0] if pr else ""
                if not _flat(pr):
                    return self._err(400, "prompt 为空")
                c = self.model.generate(_flat(pr), max_tokens=max_tokens)
        except ValueError as e:
            return self._err(400, str(e))
        except Exception as e:                  # noqa: BLE001
            return self._err(503, f"生成失败：{e}", "server_error")

        meta = self._meta({
            "ignored_messages": c.extra.get("ignored_messages", 0),
            "ms": c.ms,
            "prompt_tokens": c.prompt_tokens,
            "completion_tokens": c.completion_tokens,
        })
        if p == "/v1/chat/completions":
            obj, choice = "chat.completion", {
                "index": 0, "finish_reason": c.finish_reason,
                "message": {"role": "assistant", "content": c.text},
            }
            prefix = "chatcmpl"
        else:
            obj, choice = "text_completion", {
                "index": 0, "finish_reason": c.finish_reason, "text": c.text,
            }
            prefix = "cmpl"

        self._json(200, {
            "id": f"{prefix}-aevum-{int(t0)}",
            "object": obj,
            "created": int(t0),
            "model": self.model.name,
            "choices": [choice],
            "usage": {"prompt_tokens": c.prompt_tokens,
                      "completion_tokens": c.completion_tokens,
                      "total_tokens": c.prompt_tokens + c.completion_tokens},
            "_aevum": meta,
        })

    def log_message(self, fmt, *args) -> None:
        sys.stderr.write("[%s] %s\n" % (time.strftime("%H:%M:%S"), fmt % args))


def make_handler(model: Model):
    return type("Handler", (_Handler,), {"model": model})


def serve(model: Model, host: str = "127.0.0.1", port: int = 8080):
    """阻塞式起服务，返回 server 对象（已 serve_forever 结束）。"""
    srv = ThreadingHTTPServer((host, port), make_handler(model))
    print(f"[端点] http://{host}:{port}  （{' · '.join(ROUTES)}）", file=sys.stderr)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
    return srv
