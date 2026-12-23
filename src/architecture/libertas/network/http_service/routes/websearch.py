"""联网检索口 /api/web_search：把本机现成的搜索工具直接开给前端。

原来前端（对话窗的 /联网、浏览器窗的搜索框）打的是 /api/web_search，
但这个端点从来没接过线，一律落到 app.py 的兜底 501「这个接口还没有接到
Libertas」——菜单上有，点了没反应。

这里不新写搜索，只把 libertas.tools.legacy_tools.web_search 里已经在用的
那条路（cloud_chat.web_context 也是走它）按前端认得的字段回出来：

    {"success": true, "query": ..., "results": [{title, url, snippet}, ...]}

只搜、只回链接与摘要，不抓正文、不总结、不过模型——正文要就再走 /采集。
"""

from __future__ import annotations

from typing import Any, Dict, List

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api", tags=["websearch"])

# 这些站是聚合/视频/图片入口，标题里常带关键词、点进去没有正文。
# 一份清单两处用：cloud_chat 拼上下文时已经在躲，这里也躲一次，
# 不然卡片里前三条全是"xxx_360图片""短视频大全"。
_JUNK_HOSTS = (
    "douyin.com", "360kan.com", "haokan.baidu.com", "kuaishou.com",
    "image.so.com", "image.baidu.com", "so.com/s?", "v.qq.com", "ixigua.com",
)


def _is_junk(url: str) -> bool:
    low = (url or "").lower()
    return any(host in low for host in _JUNK_HOSTS)


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


@router.post("/web_search")
async def web_search(request: Request):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)

    try:
        body: Dict[str, Any] = await request.json()
    except Exception:
        body = {}

    query = str(body.get("query") or "").strip()
    if not query:
        return JSONResponse({"success": False, "error": "缺少 query"}, status_code=400)
    try:
        max_results = int(body.get("max_results") or 6)
    except (TypeError, ValueError):
        max_results = 6
    # 一次给一大把没有意义：人只会看前几条，翻不到就换词
    max_results = max(1, min(max_results, 20))

    try:
        from libertas.tools.legacy_tools.web_search import web_search as _search
    except Exception as exc:
        return JSONResponse({"success": False, "error": f"搜索模块不可用: {exc}"}, status_code=503)

    try:
        raw = _search(query, max_results=max_results)
    except Exception as exc:
        return JSONResponse({"success": False, "error": f"搜索失败: {exc}"}, status_code=500)

    results: List[Dict[str, str]] = []
    errors: List[str] = []
    skipped = 0
    for row in (raw or []):
        if not isinstance(row, dict):
            continue
        if row.get("error"):
            errors.append(str(row.get("error")))
            continue
        url = str(row.get("url") or "").strip()
        if not url:
            continue
        if _is_junk(url):
            skipped += 1
            continue
        results.append({
            "title": str(row.get("title") or "").strip(),
            "url": url,
            "snippet": str(row.get("snippet") or "").strip(),
        })

    payload: Dict[str, Any] = {"success": True, "query": query, "results": results,
                               "count": len(results), "skipped": skipped}
    if not results and errors:
        # 一个都没搜到：把引擎原话带回去，比一句"没搜到"有用
        payload["error"] = errors[0]
    return payload
