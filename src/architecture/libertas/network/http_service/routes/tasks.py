"""任务中心：一件工作从「可接受」走到「已完成」，中间留痕。

任务不是一个孤立的清单——它每变一次状态就写一条记录，所以：

    发布任务 → 记录(kind=task,status=open) → 通知中心知道有新活
    点完成   → 记录(kind=task,status=done)  → 告警规则 task_completed 命中

这样「任务」和「记录」「通知」「告警」是同一份事实的四个视角，不是四份数据。
"""

from __future__ import annotations

import json
import os
import threading
import time
import uuid
from pathlib import Path
from typing import Any, Dict, List

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from libertas.foundation.config.paths import data_path

from ..runtime import SESSION_COOKIE
from . import records as record_store

router = APIRouter(prefix="/api", tags=["tasks"])

_lock = threading.Lock()
_STATUSES = {"open", "assigned", "completed"}


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _path() -> Path:
    folder = Path(data_path("Desk"))
    folder.mkdir(parents=True, exist_ok=True)
    return folder / "tasks.json"


def _load() -> List[Dict[str, Any]]:
    path = _path()
    if not path.is_file():
        return []
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        return data if isinstance(data, list) else []
    except Exception:
        return []


def _save(rows: List[Dict[str, Any]]) -> None:
    path = _path()
    temp = path.with_suffix(".tmp")
    temp.write_text(json.dumps(rows, ensure_ascii=False, indent=2), encoding="utf-8")
    os.replace(temp, path)


@router.get("/tasks")
async def list_tasks(request: Request, status: str = "", q: str = ""):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    rows = _load()
    if status and status != "all":
        rows = [row for row in rows if row.get("status") == status]
    needle = (q or "").strip().lower()
    if needle:
        rows = [row for row in rows if needle in (row.get("title", "") + " " + row.get("detail", "")).lower()]
    rows.sort(key=lambda row: row.get("updated_at", 0), reverse=True)
    return {"success": True, "tasks": rows, "count": len(rows)}


@router.post("/tasks")
async def create_task(request: Request):
    user = _current_user(request)
    if not user:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        return JSONResponse({"success": False, "error": "请求体不是合法 JSON"}, status_code=400)
    title = str(payload.get("title") or "").strip()
    if not title:
        return JSONResponse({"success": False, "error": "缺少标题"}, status_code=400)

    now = time.time()
    task = {
        "id": uuid.uuid4().hex[:12],
        "title": title,
        "detail": str(payload.get("detail") or ""),
        "status": "open",
        "assignee": str(payload.get("assignee") or ""),
        "creator": getattr(user, "user_id", "") or "",
        "created_at": now,
        "updated_at": now,
    }
    with _lock:
        rows = _load()
        rows.insert(0, task)
        _save(rows)
    record_store.append_record(
        source="任务中心", kind="task", title=title, status="open",
        target=task["assignee"], tags=["task", "open"],
        raw=task["detail"], owner=task["creator"],
    )
    return {"success": True, "task": task}


@router.post("/tasks/{task_id}/{new_status}")
async def update_task_status(request: Request, task_id: str, new_status: str):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    if new_status not in _STATUSES:
        return JSONResponse({"success": False, "error": f"状态只能是 {sorted(_STATUSES)}"}, status_code=400)
    with _lock:
        rows = _load()
        task = next((row for row in rows if row.get("id") == task_id), None)
        if task is None:
            return JSONResponse({"success": False, "error": "任务不存在"}, status_code=404)
        task["status"] = new_status
        task["updated_at"] = time.time()
        _save(rows)
    record_store.append_record(
        source="任务中心", kind="task", title=task["title"],
        status="done" if new_status == "completed" else new_status,
        target=task.get("assignee", ""), tags=["task", new_status], raw=task.get("detail", ""),
    )
    return {"success": True, "task": task}


@router.delete("/tasks/{task_id}")
async def delete_task(request: Request, task_id: str):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    with _lock:
        rows = [row for row in _load() if row.get("id") != task_id]
        _save(rows)
    return {"success": True, "count": len(rows)}
