"""L1 的记录：把每一次执行/请求落成一条可引用的记录。

终端窗口里的那 400 条只活在内存，刷新就没了；而上面几层（网络、知识、报告、
告警）需要的是「一条能反复引用的事实」。所以这里给一个最小的记录存储：

    每条记录 = {id, 时间, 来源窗口, 类型, 标题, 状态, 命令/请求, 目标, 标签, 原文}

按天一个 ``YYYY-MM-DD.jsonl``，追加写、不整份重写，断电最多丢最后一行。
原文超过 256KB 就截断并标出来——不假装存了全文。

写入时会给订阅者一个钩子（目前是通知/告警层），这样「跑一次 → 出一条 → 响一声
→ 按规则判」是一条线，而不是三个窗口各自猜。
"""

from __future__ import annotations

import json
import os
import threading
import time
import uuid
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from libertas.foundation.config.paths import data_path
from libertas.workspace import pack as pack_store

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api", tags=["records"])

_MAX_RAW = 256 * 1024
_lock = threading.Lock()
_hooks: List[Callable[[Dict[str, Any]], None]] = []


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _record_dir() -> Path:
    directory = Path(data_path("Records"))
    directory.mkdir(parents=True, exist_ok=True)
    return directory


def _day_file(ts: float) -> Path:
    return _record_dir() / (time.strftime("%Y-%m-%d", time.localtime(ts)) + ".jsonl")


def add_listener(hook: Callable[[Dict[str, Any]], None]) -> None:
    """注册一个「新记录到达」的回调（通知/告警层用）。"""
    if hook not in _hooks:
        _hooks.append(hook)


def append_record(source: str = "其他", kind: str = "event", title: str = "",
                  status: str = "ok", command: str = "", target: str = "",
                  tags: Optional[List[str]] = None, raw: str = "",
                  owner: str = "") -> Dict[str, Any]:
    """写一条记录。其他模块（HTTP代发、任务、以后的动作）都调这个。"""
    now = time.time()
    text = raw or ""
    truncated = len(text) > _MAX_RAW
    record = {
        "id": uuid.uuid4().hex[:12],
        "ts": now,
        "time": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(now)),
        "source": source,
        "kind": kind,
        "title": title,
        "status": status,
        "command": command,
        "target": target,
        "tags": tags or [],
        "raw": text[:_MAX_RAW],
        "raw_truncated": truncated,
        "raw_size": len(text),
        "owner": owner,
        "pack": pack_store.pack_id(),
    }
    line = json.dumps(record, ensure_ascii=False)
    with _lock:
        path = _day_file(now)
        with open(path, "a", encoding="utf-8") as handle:
            handle.write(line + "\n")
            handle.flush()
            os.fsync(handle.fileno())
    for hook in list(_hooks):
        try:
            hook(record)
        except Exception:
            continue
    return record


def iter_records(days: int = 14) -> List[Dict[str, Any]]:
    """按天从新到旧读，返回记录列表（新在前）。"""
    folder = _record_dir()
    files = sorted([p for p in folder.glob("*.jsonl")], reverse=True)[:max(1, days)]
    rows: List[Dict[str, Any]] = []
    for path in files:
        try:
            with open(path, "r", encoding="utf-8") as handle:
                for line in handle:
                    line = line.strip()
                    if not line:
                        continue
                    try:
                        rows.append(json.loads(line))
                    except Exception:
                        continue
        except OSError:
            continue
    rows.sort(key=lambda item: item.get("ts", 0), reverse=True)
    return rows


def _filter(rows: List[Dict[str, Any]], source: str, kind: str, status: str,
            keyword: str, limit: int) -> List[Dict[str, Any]]:
    needle = (keyword or "").strip().lower()
    out: List[Dict[str, Any]] = []
    for row in rows:
        if source and row.get("source") != source:
            continue
        if kind and row.get("kind") != kind:
            continue
        if status and row.get("status") != status:
            continue
        if needle:
            hay = " ".join(str(row.get(key, "")) for key in ("title", "command", "target", "raw", "source"))
            if needle not in hay.lower():
                continue
        out.append(row)
        if len(out) >= limit:
            break
    return out


@router.get("/records")
async def list_records(request: Request, limit: int = 100, source: str = "", kind: str = "",
                       status: str = "", q: str = "", days: int = 14):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    rows = _filter(iter_records(days=days), source, kind, status, q, max(1, min(limit, 500)))
    return {"success": True, "records": rows, "count": len(rows), "dir": str(_record_dir())}


@router.post("/records")
async def create_record(request: Request):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        return JSONResponse({"success": False, "error": "请求体不是合法 JSON"}, status_code=400)
    if not str(payload.get("title") or "").strip() and not str(payload.get("raw") or "").strip():
        return JSONResponse({"success": False, "error": "标题与原文至少给一个"}, status_code=400)
    record = append_record(
        source=str(payload.get("source") or "其他"),
        kind=str(payload.get("kind") or "event"),
        title=str(payload.get("title") or ""),
        status=str(payload.get("status") or "ok"),
        command=str(payload.get("command") or ""),
        target=str(payload.get("target") or ""),
        tags=payload.get("tags") or [],
        raw=str(payload.get("raw") or ""),
        owner=str(payload.get("owner") or ""),
    )
    return {"success": True, "record": record}
