"""回路订阅：/api/loop/*。

页面（interface/web/mrhua/js/loop-subscribe.js）只认 ``success``，
而存储层返回的是 ``ok``，这里做一层转换，其余字段原样透出。
"""

from __future__ import annotations

from datetime import date
from typing import Any, Dict

from fastapi import APIRouter, Request

router = APIRouter(prefix="/api/loop", tags=["loop"])


def _runtime(request: Request):
    return request.app.state.runtime


def _translate(result: Dict[str, Any]) -> Dict[str, Any]:
    if not isinstance(result, dict):
        return {"success": False, "error": "订阅服务返回异常"}
    payload = dict(result)
    payload["success"] = bool(result.get("ok"))
    payload.pop("ok", None)
    return payload


async def _json(request: Request) -> Dict[str, Any]:
    try:
        payload = await request.json()
    except Exception:
        return {}
    return payload if isinstance(payload, dict) else {}


@router.post("/subscribe")
async def subscribe(request: Request):
    runtime = _runtime(request)
    payload = await _json(request)
    result = runtime.users.loop_subscribe(
        email=str(payload.get("email") or ""),
        scope=str(payload.get("scope") or "release"),
        consent_page=str(payload.get("page") or ""),
    )
    return _translate(result)


@router.get("/confirm")
async def confirm(request: Request, token: str = ""):
    runtime = _runtime(request)
    return _translate(runtime.users.loop_confirm(token))


@router.get("/unsubscribe")
async def unsubscribe(request: Request, token: str = ""):
    runtime = _runtime(request)
    return _translate(runtime.users.loop_unsubscribe(token))


@router.post("/visit")
async def visit(request: Request):
    """只记域名与页面组，不收 query、完整 URL、IP 与 UA。"""
    runtime = _runtime(request)
    payload = await _json(request)
    result = runtime.users.loop_record_source(
        date.today().isoformat(),
        str(payload.get("source") or "")[:120],
        str(payload.get("page_group") or "subscribe"),
    )
    return _translate(result)
