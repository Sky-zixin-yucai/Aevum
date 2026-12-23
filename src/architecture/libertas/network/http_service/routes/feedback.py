"""反馈留档口 /api/feedback。

对话窗的「满意/不满意」、反馈窗口的提交、以及斜杠命令 /反馈 都打这个端点，
但这个端点从来没接过线——一律 501「这个接口还没有接到 Libertas」，前端还
按老代码读 ``learned`` / ``param_changes``，看起来像"提交了、被学习了"，
其实一个字都没落盘。

这里给一条诚实的路：把原话连同时间、是谁写的，追加进数据目录的
``feedback.jsonl``，回 ``{success, stored, count}``。

不做的事：不改模型参数、不写系统提示词。以前那个 ``learned: true`` 的返回
是在承诺一件本机没有做的事，这里不给假承诺——要让它影响回答，得真的接一条
学习链路，那是另一件事。
"""

from __future__ import annotations

import json
import threading
import time
from typing import Any, Dict

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from libertas.foundation.config.paths import data_path

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api", tags=["feedback"])

_lock = threading.Lock()


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _file() -> str:
    return data_path("feedback.jsonl")


def _count() -> int:
    try:
        with open(_file(), "r", encoding="utf-8") as fp:
            return sum(1 for line in fp if line.strip())
    except FileNotFoundError:
        return 0
    except OSError:
        return 0


@router.post("/feedback")
async def feedback_create(request: Request):
    user = _current_user(request)
    if user is None:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)

    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}

    content = str(payload.get("content") or "").strip()
    if not content:
        return JSONResponse({"success": False, "error": "内容为空"}, status_code=400)

    row = {
        "time": time.strftime("%Y-%m-%d %H:%M:%S"),
        "owner": getattr(user, "username", "") or str(payload.get("user_id") or ""),
        "content": content,
    }
    try:
        with _lock:
            with open(_file(), "a", encoding="utf-8") as fp:
                fp.write(json.dumps(row, ensure_ascii=False) + "\n")
    except OSError as exc:
        return JSONResponse({"success": False, "error": f"写入失败: {exc}"}, status_code=500)

    return {
        "success": True,
        "stored": True,
        # 明确说清本条没有"被学习"，只有留档
        "learned": False,
        "count": _count(),
    }


@router.get("/feedback")
async def feedback_list(request: Request, limit: int = 20):
    if _current_user(request) is None:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    limit = max(1, min(int(limit or 20), 200))
    rows = []
    try:
        with open(_file(), "r", encoding="utf-8") as fp:
            for line in fp:
                line = line.strip()
                if not line:
                    continue
                try:
                    rows.append(json.loads(line))
                except ValueError:
                    continue
    except FileNotFoundError:
        pass
    except OSError as exc:
        return JSONResponse({"success": False, "error": f"读取失败: {exc}"}, status_code=500)
    return {"success": True, "feedback": rows[-limit:][::-1], "count": len(rows)}
