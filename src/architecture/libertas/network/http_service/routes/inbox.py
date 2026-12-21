"""L1 的两只「耳朵」：通知中心与事件告警。

两个窗口都不是独立的数据源——它们读的是 records 里落下的记录：

- 通知中心：记录里出现失败（status=error）或任务完成，就在这里弹一条；
  人读过的会留在盘上，未读数走 /api/notifications/stats。
- 事件告警：规则自己对记录判定。真有数据源的现在是五种：
  scan_failed（记录失败）、task_completed（任务完成）、
  brute_force（身份认证记下的登录失败，见 routes/auth.py）、
  disk_full / high_cpu（现取 psutil，不编数）。
  端口扫描、新设备、广域网消息本机拿不到入向流量，存规则时会在通知里
  明说「已保存但没有数据源」，不会假装会响。
"""

from __future__ import annotations

import json
import os
import re
import threading
import time
import uuid
from pathlib import Path
from typing import Any, Dict, List, Optional

import psutil
from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from libertas.foundation.config.paths import data_path

from ..runtime import SESSION_COOKIE
from . import records as record_store

router = APIRouter(prefix="/api", tags=["inbox"])

_lock = threading.Lock()
_rate: Dict[str, List[float]] = {}

_SUPPORTED_EVENTS = {"scan_failed", "disk_full", "high_cpu", "task_completed", "brute_force"}
_NO_SOURCE_EVENTS = {
    "port_scan_detected": "端口扫描检测（需要入向流量，本机没有采集）",
    "new_device": "新设备上线（需要局域网发现，尚未实现）",
    "wan_message": "广域网新消息（/api/wan 未实现）",
}
# 没写阈值的事件给个默认节奏，否则「暴力破解」会每错一次弹一条，人就不看了。
_DEFAULT_THRESHOLD = {"brute_force": "3次/分钟"}
_SOURCE_CATEGORY = {
    "工具箱": "tool", "HTTP请求": "scan", "任务中心": "task",
    "系统监控": "system", "终端": "system", "代码编辑器": "system",
}
_LEVEL_COLOR = {"info": "info", "warning": "warning", "critical": "error"}


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _dir() -> Path:
    folder = Path(data_path("Inbox"))
    folder.mkdir(parents=True, exist_ok=True)
    return folder


def _load(name: str, default: Any) -> Any:
    path = _dir() / name
    if not path.is_file():
        return default
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except Exception:
        return default


def _save(name: str, data: Any) -> None:
    path = _dir() / name
    temp = path.with_suffix(".tmp")
    temp.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
    os.replace(temp, path)


# ------------------------------------------------------------------ 通知

def notify(title: str, message: str = "", level: str = "info", category: str = "system") -> Dict[str, Any]:
    item = {
        "id": uuid.uuid4().hex[:12],
        "title": title,
        "message": message,
        "level": level,
        "category": category,
        "read": False,
        "created_at": int(time.time()),
    }
    with _lock:
        box = _load("notifications.json", [])
        box.insert(0, item)
        _save("notifications.json", box[:300])
    return item


@router.get("/notifications")
async def list_notifications(request: Request, category: str = "", unread: int = 0):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    rows = _load("notifications.json", [])
    if category:
        rows = [row for row in rows if row.get("category") == category]
    if unread:
        rows = [row for row in rows if not row.get("read")]
    return {"success": True, "notifications": rows, "count": len(rows)}


@router.get("/notifications/stats")
async def notification_stats(request: Request):
    rows = _load("notifications.json", [])
    by_category: Dict[str, int] = {}
    for row in rows:
        by_category[row.get("category", "system")] = by_category.get(row.get("category", "system"), 0) + 1
    return {"success": True, "stats": {
        "total": len(rows),
        "unread": len([row for row in rows if not row.get("read")]),
        "by_category": by_category,
    }}


@router.post("/notifications/read-all")
async def notification_read_all(request: Request):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    with _lock:
        rows = _load("notifications.json", [])
        for row in rows:
            row["read"] = True
        _save("notifications.json", rows)
    return {"success": True, "marked": len(rows)}


@router.post("/notifications/clear")
async def notification_clear(request: Request):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    with _lock:
        _save("notifications.json", [])
    return {"success": True}


@router.post("/notifications/{notif_id}/read")
async def notification_read(request: Request, notif_id: str):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    with _lock:
        rows = _load("notifications.json", [])
        hit = False
        for row in rows:
            if row.get("id") == notif_id:
                row["read"] = True
                hit = True
        if hit:
            _save("notifications.json", rows)
    return {"success": hit}


@router.delete("/notifications/{notif_id}")
async def notification_delete(request: Request, notif_id: str):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    with _lock:
        rows = [row for row in _load("notifications.json", []) if row.get("id") != notif_id]
        _save("notifications.json", rows)
    return {"success": True, "count": len(rows)}


# ------------------------------------------------------------------ 告警

def _threshold(value: str, default: float) -> float:
    match = re.search(r"-?\d+(?:\.\d+)?", value or "")
    return float(match.group()) if match else default


def _rate_allow(rule: Dict[str, Any]) -> bool:
    """阈值含「次」时，意思是「累计满 N 次才响一条」，不是「每分钟最多 N 条」。

    写反过一次：原先是「窗口里还没满 N 条就放行」，于是第一次失败就弹，
    真正被爆破的时候反而被限住。现在是每满 N 次响一次（N、2N、3N…）。
    """
    text = str(rule.get("threshold") or "")
    if "次" not in text:
        text = _DEFAULT_THRESHOLD.get(str(rule.get("event") or ""), "")
    if "次" not in text:
        return True
    limit = int(_threshold(text, 1)) or 1
    now = time.time()
    window = _rate.setdefault(rule["id"], [])
    window[:] = [ts for ts in window if now - ts <= 60]
    window.append(now)
    return len(window) % limit == 0


def _fire(rule: Dict[str, Any], event: str, details: str, record_id: str = "") -> None:
    if not _rate_allow(rule):
        return
    entry = {
        "id": uuid.uuid4().hex[:12],
        "time": time.strftime("%H:%M:%S", time.localtime()),
        "created_at": int(time.time()),
        "event": event,
        "severity": rule.get("severity", "warning"),
        "threshold": rule.get("threshold", ""),
        "details": details,
        "record_id": record_id,
    }
    with _lock:
        data = _load("alerts.json", {"rules": [], "history": []})
        data.setdefault("history", []).insert(0, entry)
        data["history"] = data["history"][:200]
        _save("alerts.json", data)
    notify(f"告警：{event}", details, _LEVEL_COLOR.get(entry["severity"], "warning"), "security")


def evaluate_record(record: Dict[str, Any]) -> None:
    """每条新记录都过一遍规则。"""
    data = _load("alerts.json", {"rules": [], "history": []})
    rules = data.get("rules", [])
    if not rules:
        return
    status = str(record.get("status") or "")
    kind = str(record.get("kind") or "")
    title = str(record.get("title") or "")
    target = str(record.get("target") or "")
    for rule in rules:
        event = rule.get("event")
        if event == "scan_failed" and status == "error":
            _fire(rule, event, f"{title or kind} 失败：{target or record.get('command', '')}".strip(), record.get("id", ""))
        elif event == "task_completed" and kind == "task" and status == "done":
            _fire(rule, event, f"任务完成：{title}", record.get("id", ""))
        elif event == "brute_force" and kind == "auth_failed":
            _fire(rule, event, f"{title}（来源 {target or '未知'}）", record.get("id", ""))


def evaluate_monitor() -> None:
    """磁盘/CPU 这两条现取 psutil，不靠定时任务刷记录。"""
    data = _load("alerts.json", {"rules": [], "history": []})
    rules = [rule for rule in data.get("rules", []) if rule.get("event") in ("disk_full", "high_cpu")]
    if not rules:
        return
    try:
        cpu = psutil.cpu_percent(interval=None)
        disk_percent = psutil.disk_usage(os.path.abspath(os.sep)).percent
    except Exception:
        return
    for rule in rules:
        if rule["event"] == "disk_full":
            limit = _threshold(rule.get("threshold", ""), 90)
            if disk_percent >= limit:
                _fire(rule, "disk_full", f"系统盘已用 {disk_percent:.1f}%，阈值 {limit:g}%")
        else:
            limit = _threshold(rule.get("threshold", ""), 85)
            if cpu >= limit:
                _fire(rule, "high_cpu", f"CPU {cpu:.1f}%，阈值 {limit:g}%")


@router.get("/alerts/rules")
async def alert_rules(request: Request):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    data = _load("alerts.json", {"rules": [], "history": []})
    return {"success": True, "rules": data.get("rules", [])}


@router.post("/alerts/rules")
async def alert_rule_add(request: Request):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        return JSONResponse({"success": False, "error": "请求体不是合法 JSON"}, status_code=400)
    event = str(payload.get("event") or "").strip()
    if not event:
        return JSONResponse({"success": False, "error": "缺少 event"}, status_code=400)
    rule = {
        "id": uuid.uuid4().hex[:10],
        "event": event,
        "severity": str(payload.get("severity") or "warning"),
        "threshold": str(payload.get("threshold") or ""),
        "created_at": int(time.time()),
        "supported": event in _SUPPORTED_EVENTS,
    }
    with _lock:
        data = _load("alerts.json", {"rules": [], "history": []})
        data.setdefault("rules", []).append(rule)
        _save("alerts.json", data)
    if event in _NO_SOURCE_EVENTS:
        notify("规则已保存，但暂时不会响", f"{_NO_SOURCE_EVENTS[event]}；规则留着，等数据源接上再生效。",
               "info", "security")
    return {"success": True, "rule": rule}


@router.delete("/alerts/rules/{rule_id}")
async def alert_rule_delete(request: Request, rule_id: str):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    with _lock:
        data = _load("alerts.json", {"rules": [], "history": []})
        data["rules"] = [rule for rule in data.get("rules", []) if rule.get("id") != rule_id]
        _save("alerts.json", data)
    return {"success": True}


@router.get("/alerts/history")
async def alert_history(request: Request):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    evaluate_monitor()
    data = _load("alerts.json", {"rules": [], "history": []})
    return {"success": True, "history": data.get("history", [])}


# 记录落盘后自动过一遍规则（避免循环 import，放在这里注册）
record_store.add_listener(evaluate_record)
record_store.add_listener(lambda record: (
    notify(f"{record.get('title') or record.get('kind')} 失败",
           f"{record.get('source')} · {record.get('target') or record.get('command', '')}",
           "warning", _SOURCE_CATEGORY.get(record.get("source", ""), "system"))
    # 登录失败只走 alert 规则（默认 3 次/分钟），否则每错一次密码就弹一条通知。
    if record.get("status") == "error" and record.get("kind") != "auth_failed" else None
))
