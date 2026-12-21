"""记忆读取：只读本地落盘，不碰模型。

``扫描记忆`` 存的是执行原文（谁执行的、命令是什么、退出码、完整输出），
``记忆河流`` 存的是对话记忆。两者都是磁盘上的 JSON 文件，这里只是把它们
按前端认得的字段读出来。
"""

from __future__ import annotations

import json
import os
from typing import Any, Dict, List

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api/memory", tags=["memory"])


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _memory(request: Request):
    return getattr(request.app.state.runtime.components, "memory", None)


def _shape(row: Dict[str, Any]) -> Dict[str, Any]:
    """统一成前端记忆面板直接能画的形状。"""
    context = row.get("context") or {}
    content = row.get("content") or ""
    return {
        "tag": row.get("tag", ""),
        "target": row.get("target") or context.get("target") or "",
        "tool": row.get("scan_type") or context.get("scan_type") or "",
        "time": row.get("time", ""),
        # 面板截到 300 字显示，archive 里仍是全文
        "summary": content,
        "content": content,
        "command": context.get("command", ""),
        "exit_code": context.get("exit_code", None),
        "duration_ms": context.get("duration_ms", None),
        "actor": context.get("actor", ""),
    }


@router.get("/scan_list")
async def scan_list(request: Request, limit: int = 50, target: str = "", keyword: str = ""):
    memory = _memory(request)
    if memory is None:
        return JSONResponse({"success": False, "error": "记忆系统没有装配"}, status_code=503)
    try:
        if target or keyword:
            rows = memory.search_scan_memories(target=target or None,
                                               keyword=keyword or None,
                                               limit=limit)
        else:
            rows = memory.get_recent_scan_memories(limit=limit)
    except Exception as exc:
        return JSONResponse({"success": False, "error": f"读扫描记忆失败: {exc}"}, status_code=500)
    results = [_shape(row) for row in (rows or [])]
    return {"success": True, "results": results, "count": len(results)}


@router.get("/river_list")
async def river_list(request: Request, limit: int = 50):
    memory = _memory(request)
    if memory is None:
        return JSONResponse({"success": False, "error": "记忆系统没有装配"}, status_code=503)
    try:
        rows = memory.get_recent_river_memories(limit=limit)
    except Exception as exc:
        return JSONResponse({"success": False, "error": f"读记忆河流失败: {exc}"}, status_code=500)
    results = [_shape(row) for row in (rows or [])]
    return {"success": True, "results": results, "count": len(results)}


@router.get("/stats")
async def memory_stats(request: Request):
    memory = _memory(request)
    if memory is None:
        return JSONResponse({"success": False, "error": "记忆系统没有装配"}, status_code=503)
    try:
        stats = memory.get_stats() or {}
    except Exception as exc:
        return JSONResponse({"success": False, "error": f"读记忆统计失败: {exc}"}, status_code=500)
    return {"success": True, "stats": stats}


@router.get("/index_status")
async def index_status(request: Request):
    memory = _memory(request)
    if memory is None:
        return JSONResponse({"success": False, "error": "记忆系统没有装配"}, status_code=503)

    def _count(directory: str) -> int:
        try:
            return len([f for f in os.listdir(directory) if f.endswith(".json")
                        and not f.startswith("_")])
        except Exception:
            return 0

    scan_dir = getattr(memory, "ScanMemoryDirectory", "")
    river_dir = getattr(memory, "MemoryRiverDirectory", "")
    index_file = os.path.join(scan_dir, "_index.json") if scan_dir else ""
    index_entries = 0
    if index_file and os.path.isfile(index_file):
        try:
            data = json.loads(open(index_file, "r", encoding="utf-8").read())
            for value in (data.get("index") or {}).values():
                if isinstance(value, list):
                    index_entries += len(value)
        except Exception:
            pass
    return {
        "success": True,
        "scan_dir": scan_dir,
        "river_dir": river_dir,
        "scan_files": _count(scan_dir) if scan_dir else 0,
        "river_files": _count(river_dir) if river_dir else 0,
        "scan_index_entries": index_entries,
    }
