"""桌面两个窗口的后端：系统监控与便签。

48 个窗口里，这两个是「本机就有真东西可看、不需要模型」的：

- 系统监控读 psutil（CPU/内存/磁盘/网卡/进程/监听端口），不编数据；
- 便签落一个 JSON 文件在数据目录里，关掉浏览器还在。

两个都要求已登录：这些是本机的真实信息，不给未登录的请求看。
"""

from __future__ import annotations

import json
import os
import platform
import sys
import threading
import time
import uuid
from typing import Any, Dict, List

import psutil
from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from libertas.foundation.config.paths import data_path

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api", tags=["desk"])

_notes_lock = threading.Lock()
_net_lock = threading.Lock()
_net_prev: Dict[str, Any] = {"ts": 0.0, "recv": 0, "sent": 0}


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _unauthorized():
    return JSONResponse({"success": False, "error": "未登录"}, status_code=401)


# ------------------------------------------------------------------ 系统监控

def _fmt_uptime(seconds: float) -> str:
    seconds = int(seconds)
    days, rest = divmod(seconds, 86400)
    hours, rest = divmod(rest, 3600)
    minutes, _ = divmod(rest, 60)
    if days:
        return f"{days} 天 {hours} 小时 {minutes} 分"
    if hours:
        return f"{hours} 小时 {minutes} 分"
    return f"{minutes} 分"


def _net_speed() -> Dict[str, Any]:
    """网速只能靠两次采样相减，第一次调用没有速率，就如实给 0。"""
    counters = psutil.net_io_counters()
    now = time.time()
    with _net_lock:
        prev = dict(_net_prev)
        _net_prev.update({"ts": now, "recv": counters.bytes_recv, "sent": counters.bytes_sent})
    elapsed = now - prev["ts"] if prev["ts"] else 0
    recv_speed = (counters.bytes_recv - prev["recv"]) / elapsed if elapsed > 0.2 else 0
    send_speed = (counters.bytes_sent - prev["sent"]) / elapsed if elapsed > 0.2 else 0
    return {
        "bytes_recv": counters.bytes_recv,
        "bytes_sent": counters.bytes_sent,
        "recv_speed": max(recv_speed, 0),
        "send_speed": max(send_speed, 0),
    }


@router.get("/monitor/overview")
async def monitor_overview(request: Request):
    if _current_user(request) is None:
        return _unauthorized()
    memory = psutil.virtual_memory()
    # 磁盘给系统盘：这台上跑的是 Windows，写死 "/" 会读不到东西
    root = os.environ.get("SystemDrive", "C:") + os.sep if os.name == "nt" else "/"
    try:
        usage = psutil.disk_usage(root)
        disk = {"total": usage.total, "used": usage.used, "percent": usage.percent}
    except Exception:
        disk = {}
    return {
        "success": True,
        "data": {
            "hostname": platform.node(),
            "platform": platform.system(),
            "platform_release": platform.release(),
            "machine": platform.machine(),
            "python_version": platform.python_version(),
            "uptime": _fmt_uptime(time.time() - psutil.boot_time()),
            "cpu": {
                "percent": psutil.cpu_percent(interval=0.2),
                "count_physical": psutil.cpu_count(logical=False) or 0,
                "count_logical": psutil.cpu_count(logical=True) or 0,
            },
            "memory": {
                "total": memory.total,
                "used": memory.total - memory.available,
                "percent": memory.percent,
            },
            "disk": disk,
            "network": _net_speed(),
        },
    }


@router.get("/monitor/processes")
async def monitor_processes(request: Request, sort: str = "cpu", limit: int = 40):
    if _current_user(request) is None:
        return _unauthorized()
    rows: List[Dict[str, Any]] = []
    for proc in psutil.process_iter(["pid", "name", "memory_percent"]):
        try:
            # cpu_percent(None) 是「上次调用到现在」的均值：第一次取到 0 是正常的，
            # 不为了好看去 sleep 0.1×N 个进程。
            cpu = proc.cpu_percent(None)
            rows.append({
                "pid": proc.info["pid"],
                "name": proc.info["name"] or "",
                "cpu": float(cpu or 0.0),
                "memory": float(proc.info["memory_percent"] or 0.0),
            })
        except (psutil.NoSuchProcess, psutil.AccessDenied):
            continue
    key = "memory" if str(sort).lower().startswith("mem") else "cpu"
    rows.sort(key=lambda r: r[key], reverse=True)
    return {"success": True, "processes": rows[: max(1, min(int(limit or 40), 200))]}


@router.get("/monitor/ports")
async def monitor_ports(request: Request):
    if _current_user(request) is None:
        return _unauthorized()
    ports: List[Dict[str, Any]] = []
    try:
        conns = psutil.net_connections(kind="inet")
    except (psutil.AccessDenied, PermissionError):
        return JSONResponse({"success": False, "error": "读取监听端口被系统拒绝（需要更高权限）"},
                            status_code=403)
    for conn in conns:
        if conn.status != psutil.CONN_LISTEN or not conn.laddr:
            continue
        name = ""
        if conn.pid:
            try:
                name = psutil.Process(conn.pid).name()
            except (psutil.NoSuchProcess, psutil.AccessDenied):
                name = ""
        family = "IPv6" if getattr(conn.laddr, "ip", "").count(":") > 1 else "IPv4"
        ports.append({
            "port": conn.laddr.port,
            "address": getattr(conn.laddr, "ip", "") or "0.0.0.0",
            "process": name,
            "pid": conn.pid or 0,
            "family": family,
        })
    ports.sort(key=lambda p: p["port"])
    return {"success": True, "ports": ports}


@router.get("/monitor/disks")
async def monitor_disks(request: Request):
    if _current_user(request) is None:
        return _unauthorized()
    disks: List[Dict[str, Any]] = []
    for part in psutil.disk_partitions(all=False):
        try:
            usage = psutil.disk_usage(part.mountpoint)
        except (PermissionError, OSError):
            continue
        disks.append({
            "device": part.device,
            "mountpoint": part.mountpoint,
            "fstype": part.fstype,
            "total": usage.total,
            "used": usage.used,
            "free": usage.free,
            "percent": usage.percent,
        })
    return {"success": True, "disks": disks}


@router.post("/monitor/kill/{pid}")
async def monitor_kill(request: Request, pid: int):
    if _current_user(request) is None:
        return _unauthorized()
    # 不给自己也不给系统关键进程开这个口子：监控窗口是看，不是拆房子
    protected = {0, 4, os.getpid()}
    if pid in protected:
        return JSONResponse({"success": False, "error": f"PID {pid} 受保护，不结束"}, status_code=403)
    try:
        proc = psutil.Process(pid)
        proc.terminate()
    except psutil.NoSuchProcess:
        return JSONResponse({"success": False, "error": "进程已不存在"}, status_code=404)
    except psutil.AccessDenied:
        return JSONResponse({"success": False, "error": "没有权限结束这个进程"}, status_code=403)
    except Exception as exc:
        return JSONResponse({"success": False, "error": str(exc)}, status_code=500)
    return {"success": True, "pid": pid}


# -------------------------------------------------------------------- 便签

def _notes_file() -> str:
    return data_path("Desk", "notes.json")


def _load_notes() -> List[Dict[str, Any]]:
    path = _notes_file()
    if not os.path.exists(path):
        return []
    try:
        with open(path, "r", encoding="utf-8") as fp:
            rows = json.load(fp)
        return rows if isinstance(rows, list) else []
    except Exception:
        # 文件坏了不要让整个窗口打不开：留一个坏文件备份，从空白开始
        try:
            os.replace(path, path + ".broken")
        except Exception:
            pass
        return []


def _save_notes(rows: List[Dict[str, Any]]) -> None:
    path = _notes_file()
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as fp:
        json.dump(rows, fp, ensure_ascii=False, indent=2)
    os.replace(tmp, path)


@router.get("/notes")
async def notes_list(request: Request):
    if _current_user(request) is None:
        return _unauthorized()
    rows = _load_notes()
    # 置顶在前，其余按更新时间倒序：跟人翻便签的手感一致
    rows.sort(key=lambda n: (bool(n.get("pinned")), n.get("updated_at", 0)), reverse=True)
    return {"success": True, "notes": rows}


@router.post("/notes")
async def notes_create(request: Request):
    user = _current_user(request)
    if user is None:
        return _unauthorized()
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}
    now = time.time()
    note = {
        "id": uuid.uuid4().hex[:12],
        "title": str(payload.get("title") or "新笔记"),
        "content": str(payload.get("content") or ""),
        "color": str(payload.get("color") or "#6a4c93"),
        "pinned": bool(payload.get("pinned") or False),
        "owner": getattr(user, "username", "") or "",
        "created_at": now,
        "updated_at": now,
    }
    with _notes_lock:
        rows = _load_notes()
        rows.append(note)
        _save_notes(rows)
    return {"success": True, "note": note}


@router.put("/notes/{note_id}")
async def notes_update(request: Request, note_id: str):
    if _current_user(request) is None:
        return _unauthorized()
    try:
        payload = await request.json()
    except Exception:
        payload = {}
    payload = payload or {}
    with _notes_lock:
        rows = _load_notes()
        for note in rows:
            if note.get("id") != note_id:
                continue
            for key in ("title", "content", "color"):
                if key in payload:
                    note[key] = str(payload.get(key) or "")
            if "pinned" in payload:
                note["pinned"] = bool(payload.get("pinned"))
            note["updated_at"] = time.time()
            _save_notes(rows)
            return {"success": True, "note": note}
    return JSONResponse({"success": False, "error": "便签不存在"}, status_code=404)


@router.delete("/notes/{note_id}")
async def notes_delete(request: Request, note_id: str):
    if _current_user(request) is None:
        return _unauthorized()
    with _notes_lock:
        rows = _load_notes()
        left = [n for n in rows if n.get("id") != note_id]
        if len(left) == len(rows):
            return JSONResponse({"success": False, "error": "便签不存在"}, status_code=404)
        _save_notes(left)
    return {"success": True, "deleted": note_id}
