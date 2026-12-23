"""知识库窗口「漏洞情报」的后端：/api/feeds/*。

页面上那一段（interface/web/mrhua/partials/windows/ai/knowledge.html 的
「🛡️ 漏洞情报」页签 + app-shell.js 里的 loadFeeds/loadFeedItems/loadVulnDetail）
早就写好了，缺的只是后端这几个端点——以前全部落在 app.py 的兜底 501 上，
窗口里怎么看都是「这个接口还没有接到 Libertas」。

这一层只做转发，不做判断：检索/直查/入库全在 security/feed_sync 里，
窗口拿到的就是那里算出来的结果。好处是换个窗口、换条链路看到的是同一份数。

边界：
- 只读情报；不带任何探测，不往目标发请求。联网只发生在 feed_sync 自己
  拉公开数据源（NVD / OSV / CISA-KEV / GitHub-Advisories）。
- lookup 只接受编号（CVE-… / GHSA-… / OSV-… / PYSEC-…），格式不对直接拒。
"""

from __future__ import annotations

import time
from typing import Any, Dict

from fastapi import APIRouter, Query, Request
from fastapi.responses import JSONResponse

from . import records

router = APIRouter(prefix="/api/feeds", tags=["feeds"])


def _manager():
    """进程级单例（feed_sync/singleton.py 里建的那一个）。"""
    from libertas.security.feed_sync import get_feed_sync_manager

    return get_feed_sync_manager()


def _bad(message: str, status: int = 400, **extra: Any):
    payload: Dict[str, Any] = {"success": False, "error": message}
    payload.update(extra)
    return JSONResponse(payload, status_code=status)


@router.get("/list")
def list_feeds():
    """所有情报源 + 本地已有条数（页面顶部那排源开关）。"""
    try:
        feeds = _manager().list_feeds()
    except Exception as exc:  # noqa: BLE001
        return _bad(f"读取情报源失败: {type(exc).__name__}: {exc}", 500)
    return {"success": True, "feeds": feeds}


@router.post("/config")
async def feed_config(request: Request):
    """开/关一个源。/api/feeds/config {feed_id, enabled}"""
    try:
        payload = await request.json()
    except Exception:
        return _bad("请求体不是合法 JSON")
    feed_id = str(payload.get("feed_id") or "").strip()
    if not feed_id:
        return _bad("缺少 feed_id")
    enabled = payload.get("enabled")
    interval = payload.get("interval")
    try:
        result = _manager().set_config(
            feed_id,
            enabled=None if enabled is None else bool(enabled),
            interval=interval,
        )
    except Exception as exc:  # noqa: BLE001
        return _bad(f"改配置失败: {type(exc).__name__}: {exc}", 500)
    return result


@router.post("/sync")
async def feed_sync(request: Request):
    """同步：给 feed_id 同步一个源，不给就同步全部（很慢，页面上是有意手点的）。"""
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    feed_id = str((payload or {}).get("feed_id") or "").strip()
    started = time.perf_counter()
    try:
        if feed_id:
            result = _manager().sync_source(feed_id)
        else:
            result = _manager().sync_all()
    except Exception as exc:  # noqa: BLE001
        return _bad(f"同步失败: {type(exc).__name__}: {exc}", 500)
    elapsed = round(time.perf_counter() - started, 1)
    result = dict(result or {})
    result["elapsed"] = elapsed
    # 同步是唯一会往库里写一批数据的动作，留一条记录，事后能对上时间。
    try:
        new_count = result.get("new") or result.get("total_new") or 0
        records.append_record(
            source="知识库", kind="feed_sync",
            title=f"同步{'源 ' + feed_id if feed_id else '全部情报源'}：新增 {new_count} 条",
            status="error" if result.get("error") else "ok",
            command=f"feeds.sync {feed_id or '--all'}",
            target=feed_id or "all", tags=["knowledge", "sync"],
            raw=str({k: v for k, v in result.items() if k != "sources"})[:4000],
        )
    except Exception:
        pass
    return result


@router.get("/search")
def feed_search(
    q: str = "",
    severity: str = "",
    status: str = "",
    sort: str = "cvss",
    limit: int = Query(100, ge=1, le=500),
    offset: int = Query(0, ge=0),
):
    """关键词检索本地库。q 为空表示不过滤（列出最近一批）。"""
    try:
        result = _manager().intel(
            action="search", keyword=q, severity=severity, status=status,
            sort=sort or "cvss", limit=limit, offset=offset,
        )
    except Exception as exc:  # noqa: BLE001
        return _bad(f"检索失败: {type(exc).__name__}: {exc}", 500)
    return result


@router.get("/lookup")
def feed_lookup(q: str = ""):
    """按编号直查一条：先本地，本地没有才联网取这一条。"""
    text = str(q or "").strip()
    if not text:
        return _bad("缺少 q（要查的漏洞编号）")
    started = time.perf_counter()
    try:
        result = _manager().intel(action="lookup", query=text)
    except Exception as exc:  # noqa: BLE001
        return _bad(f"直查失败: {type(exc).__name__}: {exc}", 500)
    elapsed = round(time.perf_counter() - started, 2)
    result = dict(result or {})
    result["elapsed"] = elapsed
    # 直查是「人主动点名要一条」，值得留痕；检索是随手敲的，不留。
    try:
        ok = bool(result.get("success"))
        records.append_record(
            source="知识库", kind="vuln_lookup",
            title=f"直查 {text} → {'命中' if ok else (result.get('code') or '未命中')}",
            status="ok" if ok else "error",
            command=f"feeds.lookup {text}", target=text,
            tags=["knowledge", "lookup"],
            raw=str({k: result.get(k) for k in
                     ("success", "cached", "fetched_from", "code", "error", "elapsed")}),
        )
    except Exception:
        pass
    return result


@router.post("/save")
async def feed_save(request: Request):
    """收藏一条（status=saved），之后可用「只看收藏」筛出来。"""
    try:
        payload = await request.json()
    except Exception:
        return _bad("请求体不是合法 JSON")
    query = str(payload.get("query") or payload.get("vuln_id") or "").strip()
    if not query:
        return _bad("缺少 query")
    try:
        result = _manager().intel(
            action="save", query=query,
            status=str(payload.get("status") or "saved"),
            notes=str(payload.get("notes") or ""),
        )
    except Exception as exc:  # noqa: BLE001
        return _bad(f"保存失败: {type(exc).__name__}: {exc}", 500)
    return result
