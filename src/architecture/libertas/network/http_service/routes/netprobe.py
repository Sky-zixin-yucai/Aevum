"""HTTP 请求窗口的后端：/api/http_request。

浏览器自己发不了跨域请求（CORS），也看不到对方真实的状态头和响应体。
所以请求走本机网关发出去，再把 **原始响应** 原样交回来：
状态码、响应头、响应体全文（超长截断会明确标出来）。

只放行 http/https；不代发 cookie，也不跟随到非 http 协议。
"""

from __future__ import annotations

import base64
import time
from typing import Any, Dict

import httpx
from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from ..runtime import SESSION_COOKIE
from . import records

router = APIRouter(prefix="/api", tags=["netprobe"])

_MAX_BODY = 512 * 1024          # 单次回给页面的正文上限
_TIMEOUT = 20.0                  # 秒


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _bad(message: str, status: int = 400, **extra: Any):
    payload: Dict[str, Any] = {"success": False, "error": message}
    payload.update(extra)
    return JSONResponse(payload, status_code=status)


@router.post("/http_request")
async def http_request(request: Request):
    if not _current_user(request):
        return _bad("未登录", 401)

    try:
        payload = await request.json()
    except Exception:
        return _bad("请求体不是合法 JSON")

    url = str(payload.get("url") or "").strip()
    if not url:
        return _bad("缺少 url")
    if not url.lower().startswith(("http://", "https://")):
        return _bad("只支持 http/https")

    method = str(payload.get("method") or "GET").upper()
    headers = payload.get("headers") or {}
    if not isinstance(headers, dict):
        return _bad("headers 必须是 JSON 对象")
    body = payload.get("body") or ""
    follow = bool(payload.get("follow_redirects", True))

    started = time.perf_counter()
    try:
        async with httpx.AsyncClient(follow_redirects=follow, timeout=_TIMEOUT) as client:
            response = await client.request(
                method,
                url,
                headers={str(k): str(v) for k, v in headers.items()},
                content=None if method in ("GET", "HEAD") else str(body).encode("utf-8"),
            )
    except httpx.HTTPError as exc:
        elapsed = round((time.perf_counter() - started) * 1000)
        records.append_record(
            source="HTTP请求", kind="http", title=f"{method} {url}", status="error",
            command=f"{method} {url}", target=url, tags=["http", "error"],
            raw=f"请求失败: {exc}",
        )
        return _bad(f"请求失败: {exc}", 502, elapsed_ms=elapsed)

    elapsed_ms = round((time.perf_counter() - started) * 1000)
    raw = response.content or b""
    text = raw.decode(response.encoding or "utf-8", errors="replace")
    truncated = len(text) > _MAX_BODY
    headers = dict(response.headers)
    # httpx 已经把 gzip/br 解压过了，正文是明文：再把 content-encoding、content-length
    # 原样交出去，页面上看到的头就和正文对不上了。去掉这两个，另标 decoded。
    decoded = headers.pop("content-encoding", None)
    headers.pop("content-length", None)
    ok = 200 <= response.status_code < 400
    # 二进制回包要能落地原始字节：body 是按 UTF-8 errors=replace 解的，替换字符一进来
    # .git/objects 的 zlib 流就再也解不开了。这里另给一份 base64，供页面侧还原。
    body_b64 = ""
    looks_binary = b"\x00" in raw
    if raw and not looks_binary:
        try:
            raw.decode("utf-8")
        except UnicodeDecodeError:
            looks_binary = True
    if looks_binary:
        body_b64 = base64.b64encode(raw).decode("ascii")
    # 每一次代发都留一条记录：这是 L1 的地基，上面几层（通知/告警/知识/报告）
    # 都靠它，不靠窗口自己各记一份。
    records.append_record(
        source="HTTP请求", kind="http",
        title=f"{method} {url} → {response.status_code}",
        status="ok" if ok else "error",
        command=f"{method} {url}", target=str(response.url),
        tags=["http", str(response.status_code)],
        raw=text,
    )
    return {
        "success": True,
        "url": str(response.url),
        "method": method,
        "status_code": response.status_code,
        "headers": headers,
        "body": text[:_MAX_BODY],
        "body_b64": body_b64,
        "size": len(raw),
        "truncated": truncated,
        "decoded_from": decoded,
        "elapsed_ms": elapsed_ms,
    }
