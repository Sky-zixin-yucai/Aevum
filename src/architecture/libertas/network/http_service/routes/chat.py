"""对话流：POST /api/chat/stream_token。

前端只认两种事件：``{"type":"chunk","content":...}`` 与 ``{"type":"done"}``，
错误走 ``{"type":"error","content":...}``。回复正文由 ConversationService 生成：
有可用云端密钥时来自模型，没有或调用失败退回本地规则，并在正文末尾说明原因。
"""

from __future__ import annotations

import json
import time
from typing import Iterator

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse, StreamingResponse

from libertas.application import cloud_chat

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
        try:
            configured = bool(cloud_chat.key_state().get("configured"))
        except Exception:
            configured = False
        yield _sse({
            "type": "thinking",
            "content": "正在请求云端模型" if configured else "未配置云端密钥，用本地规则回复",
        })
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
