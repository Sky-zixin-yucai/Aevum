"""净室对话：一次性、整段上下文、本地不落盘。

为什么单独开一条路：现有 /api/chat/stream_token 每轮都是「单发」，上下文靠
记忆库检索拼出来，而且每条进出都会写进记忆（落盘）。要是想「干净地聊一整段、
聊完什么都不留」，现有这条路做不到——关窗口也删不掉已经写下的记忆。

这里只保留两件事：
  1. 会话只活在内存里（SESSIONS 字典），进程退出即消失；不给它任何落盘入口：
     不写记忆、不写对话记录、不写日志正文。
  2. 每次发言把「人格 + 全history + 这句」整段发给模型，不裁剪、不摘要。
     代价是轮数多了会很慢、很贵，这是用户明确要的取舍，所以不偷偷截断。

会话是「一次性」的：drop 之后 id 就废了，同一个 id 不能复活。

和主对话唯一的差别是能力面：这里有六个只读能力，外加生成视频/图片这一个
会落盘的例外。生成出来的 mp4/png 必须存到磁盘才能播放和下载，那是产物不是
记录；对话正文、模型输出、调用日志照样一个字节都不写。
"""

from __future__ import annotations

import json
import queue
import re
import threading
import time
import uuid
from typing import Any, Dict, Iterator, List

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse, StreamingResponse

from libertas.application import agent_loop, cloud_chat

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api/chat/quiet", tags=["chat"])

# 只在这个进程的内存里。key 是前端拿到的 session_id。
SESSIONS: Dict[str, Dict] = {}
# 同时最多留几个净室会话：都是整段上下文，留太多等于把内存当数据库用
MAX_SESSIONS = 8
# 闲置多久自动清掉（秒）。一次性会话不该在内存里过夜。
IDLE_SECONDS = 6 * 3600
# 人格最长多少字：人格是给模型的系统提示，不是让它写论文
MAX_PERSONA = 4000
# 一间房里最多留几条生成记录：视频会下载到磁盘，记录太多等于变相落盘
MAX_MEDIA = 6
CHUNK_SIZE = 24

_VIDEO_LOCK = threading.Lock()
_VIDEO_SERVICE = None


def _video_service():
    """懒加载：这一间房没要过视频就不构造，也就不碰配置和网络。"""
    global _VIDEO_SERVICE
    with _VIDEO_LOCK:
        if _VIDEO_SERVICE is None:
            from libertas.media.video_generation.service import VideoGenerationService

            _VIDEO_SERVICE = VideoGenerationService()
        return _VIDEO_SERVICE


# `generate_media kind=video prompt="…"` 这种行：键值对，值可以带引号
_ARG_RE = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(?:\"([^\"]*)\"|'([^']*)'|(\S+))")


def _media_args(line: str) -> Dict[str, str]:
    tail = line.split(None, 1)
    body = tail[1] if len(tail) > 1 else ""
    args: Dict[str, str] = {}
    for match in _ARG_RE.finditer(body):
        value = match.group(2)
        if value is None:
            value = match.group(3)
        if value is None:
            value = match.group(4) or ""
        args[match.group(1).lower()] = value
    if not str(args.get("prompt") or "").strip():
        # 模型有时不写 prompt=，直接把描述跟在后面
        leftover = _ARG_RE.sub("", body).strip().strip('"').strip("'").strip()
        if leftover:
            args["prompt"] = leftover
    return args


def _sse(payload: dict) -> str:
    return "data: " + json.dumps(payload, ensure_ascii=False) + "\n\n"


def _chunks(text: str) -> Iterator[str]:
    for start in range(0, len(text), CHUNK_SIZE):
        yield text[start : start + CHUNK_SIZE]


def _sweep() -> None:
    """顺手清理闲置/超量的会话。"""
    now = time.time()
    for sid, item in list(SESSIONS.items()):
        if now - float(item.get("touched") or 0) > IDLE_SECONDS:
            SESSIONS.pop(sid, None)
    if len(SESSIONS) > MAX_SESSIONS:
        oldest = sorted(SESSIONS.items(), key=lambda kv: float(kv[1].get("touched") or 0))
        for sid, _item in oldest[: len(SESSIONS) - MAX_SESSIONS]:
            SESSIONS.pop(sid, None)


def _session_user(request: Request) -> str:
    runtime = request.app.state.runtime
    try:
        user = runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))
    except Exception:
        user = None
    if user is None:
        return ""
    return str(getattr(user, "user_id", "") or getattr(user, "username", "") or "")


def _session_tools(request: Request):
    """把装配好的工具库交给这一间房：headers/ports 这类能力要走它。"""
    try:
        return getattr(request.app.state.runtime.components, "tools", None)
    except Exception:
        return None


def _submit_media(item: Dict[str, Any], line: str) -> Dict[str, Any]:
    """提交一次生成，立刻返回「已提交」，真正的等待在后台线程里。"""
    step: Dict[str, Any] = {
        "line": line,
        "capability": agent_loop.MEDIA_TOOL,
        "label": "生成",
        "target": line,
        "ok": False,
        "duration_ms": 0,
        "summary": "",
        "command": "",
        "stdout": "",
        "stderr": "",
        "error": "",
        "hits": [],
    }
    args = _media_args(line)
    kind = "image" if str(args.get("kind") or "").strip().lower() == "image" else "video"
    prompt = str(args.get("prompt") or "").strip()
    label = "图片" if kind == "image" else "视频"
    if not prompt:
        step["error"] = "prompt 是空的：请写一条完整的画面描述（主体、场景、光线、镜头、风格）再调用"
        return step

    try:
        service = _video_service()
    except Exception as exc:
        step["error"] = "生成服务没装起来：%s: %s" % (type(exc).__name__, exc)
        return step
    try:
        if not service.is_enabled():
            step["error"] = service.disabled_reason()
            return step
    except Exception:
        pass

    media_list: List[Dict[str, Any]] = item.setdefault("media", [])
    running = [m for m in media_list if m.get("status") == "running"]
    if len(running) >= 2:
        step["error"] = "已经在生成两条了，先等它们出结果，别一直提交"
        return step

    rec: Dict[str, Any] = {
        "id": uuid.uuid4().hex[:8],
        "kind": kind,
        "label": label,
        "prompt": prompt,
        "status": "running",
        "url": "",
        "path": "",
        "error": "",
        "started": time.time(),
        "elapsed_s": 0,
    }
    media_list.append(rec)
    if len(media_list) > MAX_MEDIA:
        del media_list[: len(media_list) - MAX_MEDIA]

    def run() -> None:
        try:
            result = service.generate(prompt, kind=kind)
        except Exception as exc:
            result = {"success": False, "error": "%s: %s" % (type(exc).__name__, exc)}
        rec["status"] = "done" if result.get("success") else "failed"
        rec["url"] = str(result.get("url") or "")
        rec["path"] = str(result.get("path") or "")
        rec["error"] = str(result.get("error") or "")
        rec["elapsed_s"] = int(time.time() - float(rec.get("started") or time.time()))
        item["touched"] = time.time()

    threading.Thread(target=run, daemon=True, name="quiet-media-%s" % rec["id"]).start()
    step["ok"] = True
    step["summary"] = "已提交%s生成（任务 %s），后台在跑，完成会带文件位置回来" % (label, rec["id"])
    step["stdout"] = (
        "kind=%s\nprompt=%s\ntask=%s\n状态=生成中（通常一两分钟，上限十分钟）\n"
        "不要重复提交同一条；先回答用户别的，结果出来会单独推到界面。"
        % (kind, prompt, rec["id"])
    )
    return step


def _execute(item: Dict[str, Any], calls: List[str]) -> Dict[str, Any]:
    """生成类走本模块，其余六个能力交给工具路由的同步分发。"""
    from libertas.network.http_service.routes import tools as tools_route

    media_calls = [c for c in calls if c.split(None, 1)[0].lower() == agent_loop.MEDIA_TOOL]
    rest = [c for c in calls if c not in media_calls]
    steps: List[Dict[str, Any]] = [_submit_media(item, line) for line in media_calls]
    if rest:
        try:
            tools_route.set_default_library(item.get("tools"))
            outcome = tools_route._dispatch_sync(None, None, rest)
            steps.extend(outcome.get("steps") or [])
        except Exception as exc:
            steps.extend(
                [
                    {"line": c, "ok": False, "error": "%s: %s" % (type(exc).__name__, exc)}
                    for c in rest
                ]
            )
    return {"steps": steps}


@router.post("/open")
async def open_session(request: Request):
    """开一间净室：只收人格，不建任何记录。"""
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    persona = str((payload or {}).get("persona") or "").strip()[:MAX_PERSONA]
    _sweep()
    sid = uuid.uuid4().hex
    SESSIONS[sid] = {
        "persona": persona,
        "turns": [],          # [{role, content}] 全部原文，不删不改
        "media": [],          # 生成记录：只有产物路径，没有对话内容
        "tools": _session_tools(request),
        "created": time.time(),
        "touched": time.time(),
        "owner": _session_user(request),
    }
    state = {}
    try:
        state = cloud_chat.key_state()
    except Exception:
        state = {}
    return {
        "success": True,
        "session_id": sid,
        "model": state.get("model") or "",
        "configured": bool(state.get("configured")),
        "note": "" if state.get("configured") else "没有配置云端密钥，只能回错误提示",
    }


@router.post("/say")
async def say(request: Request):
    """发一句，整段上下文发给模型；正文只在内存里追加。"""
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    sid = str((payload or {}).get("session_id") or "")
    message = str((payload or {}).get("message") or "").strip()
    item = SESSIONS.get(sid)
    if item is None:
        return JSONResponse({"success": False, "error": "这间净室已经结束，请重新开一间"}, status_code=409)
    if not message:
        return JSONResponse({"success": False, "error": "消息不能为空"}, status_code=400)

    persona = str(item.get("persona") or "")
    turns: List[Dict[str, str]] = item["turns"]

    head = (persona + "\n\n") if persona else ""
    system_text = head + agent_loop.TOOL_CARD + "\n\n" + agent_loop.MEDIA_CARD

    messages: List[Dict[str, str]] = [{"role": "system", "content": system_text}]
    messages.extend(turns)                      # 全文历史，不截断
    messages.append({"role": "user", "content": message})

    def generate() -> Iterator[str]:
        events: "queue.Queue" = queue.Queue()

        def chat_fn(msgs, timeout: float = 40.0) -> Dict[str, Any]:
            return cloud_chat.chat_history(msgs, timeout=int(timeout), quiet=True)

        def execute_fn(calls: List[str]) -> Dict[str, Any]:
            return _execute(item, calls)

        def worker() -> None:
            try:
                result = agent_loop.run_agent(
                    messages,
                    chat_fn,
                    execute_fn,
                    max_steps=4,
                    total_seconds=240.0,
                    per_call_timeout=70.0,
                    capability_names=agent_loop.CAPABILITY_NAMES + (agent_loop.MEDIA_TOOL,),
                )
                events.put(("final", result))
            except Exception as exc:
                events.put(("crash", "%s: %s" % (type(exc).__name__, exc)))

        yield _sse({"type": "thinking", "content": "整段上下文 %d 轮，发给模型…" % (len(turns) // 2 + 1)})
        threading.Thread(target=worker, daemon=True, name="quiet-agent").start()

        while True:
            try:
                kind, payload_item = events.get(timeout=20)
            except queue.Empty:
                yield _sse({"type": "thinking", "content": "还在跑…"})
                continue
            if kind == "crash":
                yield _sse({"type": "error", "content": str(payload_item)})
                return
            result = payload_item or {}
            if not result.get("ok"):
                yield _sse({"type": "error", "content": str(result.get("error") or "调用失败")})
                return
            thinking = str(result.get("thinking") or "").strip()
            if thinking:
                yield _sse({"type": "thinking", "content": thinking})
            reply = str(result.get("text") or "")
            for piece in _chunks(reply):
                yield _sse({"type": "chunk", "content": piece})
                time.sleep(0.008)
            turns.append({"role": "user", "content": message})
            turns.append({"role": "assistant", "content": str(result.get("raw") or reply)})
            item["touched"] = time.time()
            running = [m for m in (item.get("media") or []) if m.get("status") == "running"]
            yield _sse({"type": "done", "turns": len(turns) // 2, "media_running": len(running)})
            return

    return StreamingResponse(
        generate(),
        media_type="text/event-stream",
        headers={"Cache-Control": "no-cache", "X-Accel-Buffering": "no"},
    )


@router.get("/media")
async def media(request: Request, session_id: str = ""):
    """净室生成的产物状态：前端轮询它，done 就把播放器贴出来。"""
    item = SESSIONS.get(session_id)
    if item is None:
        return {"success": False, "alive": False, "items": []}
    rows = []
    for rec in item.get("media") or []:
        rows.append(
            {
                "id": rec.get("id"),
                "kind": rec.get("kind"),
                "label": rec.get("label"),
                "prompt": rec.get("prompt"),
                "status": rec.get("status"),
                "url": rec.get("url"),
                "path": rec.get("path"),
                "error": rec.get("error"),
                "elapsed_s": rec.get("elapsed_s"),
            }
        )
    return {"success": True, "alive": True, "items": rows}


@router.post("/drop")
async def drop(request: Request):
    """烧掉这间净室：内存里那条连同上下文一起删。"""
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    sid = str((payload or {}).get("session_id") or "")
    existed = bool(SESSIONS.pop(sid, None))
    return {"success": True, "dropped": existed, "alive": len(SESSIONS)}


@router.get("/state")
async def state(request: Request, session_id: str = ""):
    item = SESSIONS.get(session_id)
    if item is None:
        return {"success": False, "alive": False}
    return {
        "success": True,
        "alive": True,
        "turns": len(item["turns"]) // 2,
        "chars": sum(len(str(t.get("content") or "")) for t in item["turns"]),
        "media": len(item.get("media") or []),
    }
