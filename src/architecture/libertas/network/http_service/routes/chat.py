"""对话流：POST /api/chat/stream_token。

前端只认两种事件：``{"type":"chunk","content":...}`` 与 ``{"type":"done"}``，
错误走 ``{"type":"error","content":...}``，思考走 ``{"type":"thinking","content":...}``。
回复正文由 ConversationService 生成：有可用云端密钥时来自模型，没有或调用失败
退回本地规则，并在正文末尾说明原因。thinking 事件先发一条状态，模型返回后
再把模型自己写下的推理补发一条——不拿状态文案冒充思考。
"""

from __future__ import annotations

import json
import time
from typing import Iterator

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse, StreamingResponse

from libertas.application import cloud_chat

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api/chat", tags=["chat"])

CHUNK_SIZE = 24


def _session_user(request: Request):
    """对话属于谁，只认会话里的登录人。

    以前 user_id 是前端传上来的，谁都能填一个别人的号——上下文隔离就成了摆设。
    现在有登录态就用登录人；没有登录态（本地未登录试用）才退到前端传的值。
    """
    runtime = request.app.state.runtime
    try:
        user = runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))
    except Exception:
        user = None
    if user is not None:
        return str(getattr(user, "user_id", "") or getattr(user, "username", "") or "")
    return ""


def _sse(payload: dict) -> str:
    return "data: " + json.dumps(payload, ensure_ascii=False) + "\n\n"


def _chunks(text: str) -> Iterator[str]:
    for start in range(0, len(text), CHUNK_SIZE):
        yield text[start : start + CHUNK_SIZE]


def _conversation(runtime):
    system = getattr(runtime, "system", None)
    return getattr(system, "_conversation", None)


@router.post("/stream_token")
async def stream_token(request: Request):
    runtime = request.app.state.runtime
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    message = str((payload or {}).get("message") or "").strip()
    user_id = _session_user(request) or str((payload or {}).get("user_id") or "anonymous")
    if not message:
        return JSONResponse({"success": False, "error": "消息不能为空"}, status_code=400)

    def generate() -> Iterator[str]:
        try:
            state = cloud_chat.key_state()
            configured = bool(state.get("configured"))
        except Exception:
            state, configured = {}, False
        if configured:
            yield _sse({
                "type": "thinking",
                "content": "请求 %s（%s）…" % (state.get("model") or "模型", state.get("endpoint") or "云端"),
            })
        else:
            yield _sse({"type": "thinking", "content": "未配置云端密钥，用本地规则回复"})

        try:
            reply = runtime.reply(message, user_id)
        except Exception as exc:  # 单轮失败不影响服务
            yield _sse({"type": "error", "content": f"处理失败：{exc}"})
            return

        conversation = _conversation(runtime)
        thinking = str(getattr(conversation, "last_thinking", "") or "").strip()
        if thinking:
            yield _sse({"type": "thinking", "content": thinking})

        for piece in _chunks(reply or ""):
            yield _sse({"type": "chunk", "content": piece})
            time.sleep(0.008)
        yield _sse({"type": "done"})

    return StreamingResponse(
        generate(),
        media_type="text/event-stream",
        headers={"Cache-Control": "no-cache", "X-Accel-Buffering": "no"},
    )
