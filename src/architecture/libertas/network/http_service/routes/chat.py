"""对话流：POST /api/chat/stream_token。

前端只认两种事件：``{"type":"chunk","content":...}`` 与 ``{"type":"done"}``，
错误走 ``{"type":"error","content":...}``。回复正文来自 Libertas 的本地规则
对话服务（ConversationService），不假装接入云端模型。
"""

from __future__ import annotations

import json
import time
from typing import Iterator

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse, StreamingResponse

router = APIRouter(prefix="/api/chat", tags=["chat"])

CHUNK_SIZE = 24


def _sse(payload: dict) -> str:
    return "data: " + json.dumps(payload, ensure_ascii=False) + "\n\n"


def _chunks(text: str) -> Iterator[str]:
    for start in range(0, len(text), CHUNK_SIZE):
        yield text[start : start + CHUNK_SIZE]


@router.post("/stream_token")
async def stream_token(request: Request):
    runtime = request.app.state.runtime
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    message = str((payload or {}).get("message") or "").strip()
    user_id = str((payload or {}).get("user_id") or "anonymous")
    if not message:
        return JSONResponse({"success": False, "error": "消息不能为空"}, status_code=400)

    def generate() -> Iterator[str]:
        yield _sse({"type": "thinking", "content": "本地规则模式处理中"})
        try:
            reply = runtime.reply(message, user_id)
        except Exception as exc:  # 单轮失败不影响服务
            yield _sse({"type": "error", "content": f"处理失败：{exc}"})
            return
        for piece in _chunks(reply or ""):
            yield _sse({"type": "chunk", "content": piece})
            time.sleep(0.008)
        yield _sse({"type": "done"})

    return StreamingResponse(
        generate(),
        media_type="text/event-stream",
        headers={"Cache-Control": "no-cache", "X-Accel-Buffering": "no"},
    )
