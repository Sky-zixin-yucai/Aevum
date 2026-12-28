# serve.py —— 把常驻 std_chat 包成一个 OpenAI 兼容的本地 HTTP 端点
#
#   python src/kernel/common/skill/lang/serve.py --state build/gpt2_f60.state.state
#
# 只用标准库，没有 web 框架。语义先说清：这只模型是续写模型，没做过指令微调，
# 所以 /v1/chat/completions 只取最后一条消息的 content 当续写起点，前面几条不参与
# 计算（在响应的 _aevum.ignored_messages 里报出被忽略的条数）。格式服从 OpenAI，
# openai SDK / Chatbox 这类客户端能连；行为是续写，不是答问。
#
# 并发：std_chat 是"一问一答"的 stdin/stdout 协议，多线程同时写会串行错乱，
# 所以这里用一把进程内的锁串行化。同一个进程一次只服务一个请求。
#
# 温度/头数在 std_chat 启动时定死，请求里的 temperature 不会改它；
# 响应 _aevum 里报出服务端实际在用的值，不假装支持。

import argparse
import json
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))


def _core_dir():
    """往上层找仓库里的 src/kernel/common/skill/lang，从这里借对话器。"""
    here = Path(__file__).resolve().parent
    for d in [here, *here.parents]:
        cand = d / "src" / "kernel" / "common" / "skill" / "lang"
        if (cand / "chat_talk.py").is_file():
            return cand
    raise SystemExit("找不到内核侧的 chat_talk.py：services/ 得放在仓库根下")


sys.path.insert(0, str(_core_dir()))

from chat_talk import (  # noqa: E402
    Decoder,
    Engine,
    _find_corpus_file,
    _guess_exe,
    read_head,
    resolve_main,
)

LOCK = threading.Lock()
SVC = {}


def boot(a):
    from tokenizers import Tokenizer

    state = Path(a.state)
    if not state.is_file():
        raise SystemExit(f"权重不存在：{state}")
    tok_path = Path(a.tok) if a.tok else state.with_name("tokenizer.json")
    if not tok_path.is_file():
        tok_path = _find_corpus_file("tokenizer.json")
    vocab = Path(a.vocab) if a.vocab else state.with_name("vocab.txt")
    if not vocab.is_file():
        vocab = _find_corpus_file("vocab.txt")
    if not tok_path or not vocab:
        raise SystemExit("找不到 tokenizer.json / vocab.txt，请用 --tok/--vocab 指定")

    head = read_head(state)
    kind = head["kind"] if head else "mcpk"
    main_file, why = resolve_main(state, kind)
    exes = [Path(a.exe)] if a.exe else _guess_exe(kind)
    if not exes:
        raise SystemExit("找不到后端 exe（新档要 std_chat*.exe 等），请用 --exe 指定")

    eng = Engine(exes, a.temp, a.topk, kind)
    if not eng.ensure(main_file):
        raise SystemExit(f"权重读不进来：{main_file}")
    print(f"[权重] {state} → {why}", file=sys.stderr)

    SVC.update({
        "state": state, "kind": kind, "main": main_file, "eng": eng,
        "tok": Tokenizer.from_file(str(tok_path)), "vocab": vocab,
        "ctx": a.ctx, "temp": a.temp, "topk": a.topk,
        "max_tokens": a.max_tokens, "model": a.model,
    })
    print(f"[端点] 温度 {a.temp} / top-k {a.topk} / 窗口 {a.ctx} / 名字 {a.model}",
          file=sys.stderr)


def gen(prompt, max_tokens):
    """续写一段。返回 (文本, prompt 长度, 生成数, 停因)。"""
    with LOCK:
        f2, _ = resolve_main(SVC["state"], SVC["kind"])
        if not SVC["eng"].ensure(f2):
            raise RuntimeError("后端进程不可用，权重可能被替换或删除")
        ctx = SVC["ctx"]
        ids = SVC["tok"].encode(prompt).ids
        n_prompt = len(ids)
        if not ids:
            ids = [50256]
        dec = Decoder(str(SVC["vocab"]))
        pieces, made, finish = [], 0, "length"
        for _ in range(max_tokens):
            t = SVC["eng"].forward(ids)
            if t == 0:                      # <|endoftext|>
                finish = "stop"
                break
            ids.append(t)
            if len(ids) > ctx:
                ids = ids[-ctx:]
            made += 1
            s = dec.feed(t)
            if s:
                pieces.append(s)
        if dec.buf:
            pieces.append(dec.buf.decode("utf-8", errors="replace"))
        return "".join(pieces), n_prompt, made, finish


def _flat(x):
    """content 可能是 str，也可能是 [{"type":"text","text":...}] 这类分段。"""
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


class H(BaseHTTPRequestHandler):
    server_version = "aevum-openai/0.1"

    def _json(self, code, obj):
        body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        self.wfile.write(body)

    def _err(self, code, msg, kind="invalid_request_error"):
        self._json(code, {"error": {"message": msg, "type": kind}})

    def _body(self):
        n = int(self.headers.get("Content-Length") or 0)
        if n <= 0:
            return None
        try:
            return json.loads(self.rfile.read(n).decode("utf-8"))
        except (ValueError, UnicodeDecodeError):
            return None

    def _meta(self, extra=None):
        m = {"model": SVC["model"], "context": SVC["ctx"],
             "temperature": SVC["temp"], "top_k": SVC["topk"],
             "semantics": "continuation"}
        if extra:
            m.update(extra)
        return m

    def do_OPTIONS(self):
        self.send_response(204)
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Headers", "content-type, authorization")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.end_headers()

    def do_GET(self):
        p = self.path.split("?")[0].rstrip("/") or "/"
        if p == "/health":
            h = read_head(SVC["state"])
            self._json(200, {"ok": True, "model": SVC["model"],
                             "steps": h["steps"] if h else None,
                             "_aevum": self._meta()})
        elif p == "/v1/models":
            self._json(200, {"object": "list", "data": [{
                "id": SVC["model"], "object": "model",
                "created": int(SVC["state"].stat().st_mtime),
                "owned_by": "aevum"}]})
        elif p == "/":
            self._json(200, {
                "service": "aevum openai-compatible endpoint",
                "routes": ["GET /health", "GET /v1/models",
                           "POST /v1/chat/completions", "POST /v1/completions"],
                "note": "续写模型；/v1/chat/completions 只取最后一条消息当起点",
                "_aevum": self._meta()})
        else:
            self._err(404, f"没有这个路由：{p}", "not_found")

    def do_POST(self):
        p = self.path.split("?")[0].rstrip("/")
        if p not in ("/v1/chat/completions", "/v1/completions"):
            return self._err(404, f"没有这个路由：{p}", "not_found")
        b = self._body()
        if not isinstance(b, dict):
            return self._err(400, "请求体不是合法 JSON 对象")
        if b.get("stream"):
            return self._err(400, "stream 没实现；请置 false。"
                                  "要流式得让 std_chat 逐 token 回吐并改这里的写出方式")
        max_tokens = b.get("max_tokens") or b.get("max_completion_tokens") or SVC["max_tokens"]
        try:
            max_tokens = max(1, min(int(max_tokens), 512))
        except (TypeError, ValueError):
            return self._err(400, "max_tokens 不是整数")

        ignored = 0
        if p == "/v1/chat/completions":
            msgs = b.get("messages")
            if not isinstance(msgs, list) or not msgs:
                return self._err(400, "messages 必须是非空数组")
            last = msgs[-1] if isinstance(msgs[-1], dict) else {}
            prompt = _flat(last.get("content"))
            ignored = max(0, len(msgs) - 1)
            if not prompt:
                return self._err(400, "最后一条消息没有可续写的内容")
        else:
            pr = b.get("prompt")
            if isinstance(pr, list):
                pr = pr[0] if pr else ""
            prompt = _flat(pr)
            if not prompt:
                return self._err(400, "prompt 为空")

        t0 = time.time()
        try:
            text, n_p, n_c, finish = gen(prompt, max_tokens)
        except Exception as e:  # noqa: BLE001
            return self._err(503, f"生成失败：{e}", "server_error")
        ms = int((time.time() - t0) * 1000)
        cid = f"{'chatcmpl' if p == '/v1/chat/completions' else 'cmpl'}-aevum-{int(t0)}"
        meta = self._meta({"ignored_messages": ignored, "ms": ms,
                           "prompt_tokens": n_p, "completion_tokens": n_c})
        if p == "/v1/chat/completions":
            choice = {"index": 0, "finish_reason": finish,
                      "message": {"role": "assistant", "content": text}}
            obj = "chat.completion"
        else:
            choice = {"index": 0, "finish_reason": finish, "text": text}
            obj = "text_completion"
        self._json(200, {
            "id": cid, "object": obj, "created": int(t0), "model": SVC["model"],
            "choices": [choice],
            "usage": {"prompt_tokens": n_p, "completion_tokens": n_c,
                      "total_tokens": n_p + n_c},
            "_aevum": meta,
        })

    def log_message(self, fmt, *args):
        sys.stderr.write("[%s] %s\n" % (time.strftime("%H:%M:%S"), fmt % args))


def main():
    ap = argparse.ArgumentParser(description="OpenAI 兼容端点，后端是常驻 std_chat")
    ap.add_argument("--state", default=None, help="权重 .state（必给）")
    ap.add_argument("--exe", default=None, help="std_chat 可执行文件；不给就按规模挑")
    ap.add_argument("--tok", default=None)
    ap.add_argument("--vocab", default=None)
    ap.add_argument("--ctx", type=int, default=64, help="窗口，默认 64")
    ap.add_argument("--temp", type=float, default=0.8)
    ap.add_argument("--topk", type=int, default=40)
    ap.add_argument("--max-tokens", type=int, default=32, help="单次默认续写长度上限")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--model", default="aevum-gpt2-finetuned", help="对外报的模型名")
    a = ap.parse_args()
    if not a.state:
        ap.error("缺少 --state：权重路径必给")

    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass

    boot(a)
    srv = ThreadingHTTPServer((a.host, a.port), H)
    print(f"[端点] http://{a.host}:{a.port}  "
          f"（/health · /v1/models · /v1/chat/completions · /v1/completions）",
          file=sys.stderr)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        SVC["eng"].close()
        srv.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
