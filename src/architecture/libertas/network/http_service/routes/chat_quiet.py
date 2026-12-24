"""净室对话：一次性、整段上下文、本地不落盘。

为什么单独开一条路：现有 /api/chat/stream_token 每轮都是「单发」，上下文靠
记忆库检索拼出来，而且每条进出都会写进记忆（落盘）。要是想「干净地聊一整段、
聊完什么都不留」，现有这条路做不到——关窗口也删不掉已经写下的记忆。

这里只保留两件事：
  1. 会话只活在内存里（SESSIONS 字典），进程退出即消失；不给它任何落盘入口：
     不写记忆、不写对话记录、不写日志正文。
  2. 每次发言都把「人格 + 全history + 这句」整段发给模型，不裁剪、不摘要。
     代价是轮数多了会很慢、很贵，这是用户明确要的取舍，所以不偷偷截断。

会话是「一次性」的：drop 之后 id 就废了，同一个 id 不能复活。
"""

from __future__ import annotations

import json
import time
import uuid
from typing import Dict, Iterator, List

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse, StreamingResponse

from libertas.application import cloud_chat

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
CHUNK_SIZE = 24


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

    messages: List[Dict[str, str]] = []
    if persona:
        messages.append({"role": "system", "content": persona})
    messages.extend(turns)                      # 全文历史，不截断
    messages.append({"role": "user", "content": message})

    def generate() -> Iterator[str]:
        yield _sse({"type": "thinking", "content": "整段上下文 %d 轮，发给模型…" % (len(turns) // 2 + 1)})
        result = cloud_chat.chat_history(messages, quiet=True)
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
        turns.append({"role": "assistant", "content": reply})
        item["touched"] = time.time()
        yield _sse({"type": "done", "turns": len(turns) // 2})

    return StreamingResponse(
        generate(),
        media_type="text/event-stream",
        headers={"Cache-Control": "no-cache", "X-Accel-Buffering": "no"},
    )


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
    }
