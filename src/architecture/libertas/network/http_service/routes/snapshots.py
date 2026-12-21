"""快照与回滚：把「代码 + 配置」的当前状态存成一份可回滚的快照。

为什么是这个语义：窗口原文写的是「修改配置、更新工具或调整权限前创建快照，
出错时一键回滚。快照包含代码和配置文件」。所以这里存的是仓库工作区的整体状态，
不是单个工具的版本号（工具版本回退在 toolinstaller/版本发布那边）。

做法（尽量不动用户的 git 状态）：

1. 拍快照：`git stash create` 会把「已跟踪文件的当前内容」写成一个 commit 对象，
   但不动 index、不动分支、不动 stash 列表。生成的对象再挂到 refs/aevm/snapshots/<id>
   上，免得被 git gc 回收。
2. 回滚：`git restore --source=<快照> --worktree -- .`，只改工作区、不碰 index，
   所以 `git status` 里用户原本暂存了什么不会被搅乱。
3. 回滚前先自动拍一份备份快照，回滚本身也是可撤销的。
4. 检查变更：拿最近一份快照和当前工作区比，加未跟踪文件，报「新增/修改/删除」。

诚实的边界：
- 只覆盖被 git 跟踪的文件。.gitignore 里的东西（比如 .excluded 运行日志、
  D:\\LibertasData 下的数据）不进快照，回滚也不会动它们。
- 快照之后新出现、且已经被提交的文件，回滚不会删掉它（不替用户删文件）。
- 回滚需要重启服务才生效（改的是磁盘上的 .py）。
"""

from __future__ import annotations

import json
import subprocess
import time
import uuid
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from libertas.foundation.config.paths import data_path

from ..runtime import SESSION_COOKIE
from . import records as record_store

router = APIRouter(prefix="/api", tags=["snapshots"])

# routes → http_service → network → libertas → architecture → src → 仓库根
_REPO = Path(__file__).resolve().parents[6]
_STORE = Path(data_path("Snapshots"))
_INDEX = _STORE / "snapshots.json"
_AUTO = _STORE / "auto.json"
_REF_PREFIX = "refs/aevm/snapshots/"
_GIT_TIMEOUT = 180
_KEEP = 40                      # 最多留 40 份，多了从最旧的开始删


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _git(*args: str) -> Tuple[int, str, str]:
    try:
        done = subprocess.run(
            ["git", "-C", str(_REPO), *args],
            capture_output=True, timeout=_GIT_TIMEOUT,
        )
    except Exception as exc:  # pragma: no cover - 直接把异常原文带出去
        return 1, "", f"git 调用失败: {exc}"
    out = (done.stdout or b"").decode("utf-8", "replace")
    err = (done.stderr or b"").decode("utf-8", "replace")
    return done.returncode, out, err


def _load_index() -> List[Dict[str, Any]]:
    if not _INDEX.is_file():
        return []
    try:
        rows = json.loads(_INDEX.read_text(encoding="utf-8"))
    except Exception:
        return []
    return rows if isinstance(rows, list) else []


def _save_index(rows: List[Dict[str, Any]]) -> None:
    _STORE.mkdir(parents=True, exist_ok=True)
    _INDEX.write_text(json.dumps(rows, ensure_ascii=False, indent=2), encoding="utf-8")


def _auto_enabled() -> bool:
    if not _AUTO.is_file():
        return False
    try:
        return bool(json.loads(_AUTO.read_text(encoding="utf-8")).get("enabled"))
    except Exception:
        return False


def _set_auto(enabled: bool) -> bool:
    _STORE.mkdir(parents=True, exist_ok=True)
    _AUTO.write_text(json.dumps({"enabled": bool(enabled)}, ensure_ascii=False), encoding="utf-8")
    return bool(enabled)


def _prune(rows: List[Dict[str, Any]]) -> List[Dict[str, Any]]:
    if len(rows) <= _KEEP:
        return rows
    keep, drop = rows[:_KEEP], rows[_KEEP:]
    for row in drop:
        _git("update-ref", "-d", _REF_PREFIX + row["id"])
    return keep


def create_snapshot(label: str, owner: str = "", quiet: bool = False,
                    kind: str = "manual") -> Dict[str, Any]:
    """拍一份快照并登记。返回 {success, snapshot, error}。"""
    if not (_REPO / ".git").exists():
        return {"success": False, "error": f"{_REPO} 不是 git 仓库，快照没有依据"}

    rc, head, err = _git("rev-parse", "HEAD")
    if rc != 0:
        return {"success": False, "error": "读不到 HEAD: " + err.strip()}

    rc, stashed, err = _git("stash", "create")
    if rc != 0:
        return {"success": False, "error": "git stash create 失败: " + err.strip()}
    sha = stashed.strip() or head.strip()      # 工作区干净时直接用 HEAD
    dirty = bool(stashed.strip())

    snap_id = uuid.uuid4().hex[:12]
    rc, _, err = _git("update-ref", _REF_PREFIX + snap_id, sha)
    if rc != 0:
        return {"success": False, "error": "挂 ref 失败: " + err.strip()}

    now = time.time()
    entry = {
        "id": snap_id,
        "label": (label or "").strip()[:80] or "未命名快照",
        "time": time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(now)),
        "ts": now,
        "sha": sha,
        "dirty": dirty,
        "kind": kind,       # manual / auto / backup；backup 只当保险，不当比较基准
    }
    rows = [entry] + _load_index()
    rows = _prune(rows)
    _save_index(rows)

    if not quiet:
        record_store.append_record(
            source="快照", kind="snapshot_create",
            title=f"创建快照：{entry['label']}",
            status="ok",
            target=f"refs/aevm/snapshots/{snap_id}",
            tags=["快照", "含未提交改动" if dirty else "工作区干净"],
            raw=f"sha={sha}\n含未提交改动={dirty}\n快照数={len(rows)}",
            owner=owner,
        )
    return {"success": True, "snapshot": entry, "error": ""}


@router.get("/snapshots/list")
async def snapshots_list(request: Request):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    rows = _load_index()
    return {
        "success": True,
        "snapshots": rows,
        "count": len(rows),
        "repo": str(_REPO),
        "scope": "只包含被 git 跟踪的代码与配置；.gitignore 里的运行数据不进快照",
    }


@router.post("/snapshots/create")
async def snapshots_create(request: Request):
    user = _current_user(request)
    if not user:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    try:
        body = await request.json()
    except Exception:
        body = {}
    label = str((body or {}).get("label") or "").strip()
    result = create_snapshot(label, owner=getattr(user, "username", "") or "")
    if not result["success"]:
        return JSONResponse(result, status_code=500)
    return result


@router.get("/snapshots/check")
async def snapshots_check(request: Request):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    rows = _load_index()
    # 自动备份是「回滚前的保险」，不是比较基准：否则刚回滚完再看检查，
    # 会显示「修改 1」——那是相对备份的差异，看着像回滚没成功。
    base_rows = [row for row in rows if row.get("kind") != "backup"] or rows
    if not base_rows:
        return {"success": True, "added": [], "modified": [], "deleted": [],
                "base": None, "note": "还没有快照，先创建一份才能比较"}

    base = base_rows[0]
    rc, out, err = _git("diff", "--name-status", base["sha"])
    if rc != 0:
        return JSONResponse({"success": False, "error": "git diff 失败: " + err.strip()},
                            status_code=500)

    added: List[str] = []
    modified: List[str] = []
    deleted: List[str] = []
    for line in out.splitlines():
        parts = line.split("\t")
        if len(parts) < 2:
            continue
        code, path = parts[0][:1], parts[-1]
        if code == "A":
            added.append(path)
        elif code == "D":
            deleted.append(path)
        elif code in ("M", "T"):
            modified.append(path)
        elif code == "R":
            added.append(path)

    rc, out, _ = _git("ls-files", "--others", "--exclude-standard")
    untracked = [line for line in out.splitlines() if line.strip()] if rc == 0 else []
    for path in untracked:
        if path not in added:
            added.append(path)

    return {
        "success": True,
        "added": added,
        "modified": modified,
        "deleted": deleted,
        "untracked": untracked,
        "base": {"id": base["id"], "label": base["label"], "time": base["time"]},
        "note": "对比的是最近一份快照；新增里包含尚未提交的新文件（打 ? 的那类）",
    }


@router.get("/snapshots/auto")
async def snapshots_auto_get(request: Request):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    return {"success": True, "enabled": _auto_enabled()}


@router.post("/snapshots/auto")
async def snapshots_auto_set(request: Request):
    user = _current_user(request)
    if not user:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    try:
        body = await request.json()
    except Exception:
        return JSONResponse({"success": False, "error": "请求体不是合法 JSON"}, status_code=400)
    enabled = bool((body or {}).get("enabled"))
    _set_auto(enabled)
    record_store.append_record(
        source="快照", kind="snapshot_auto",
        title=("开启自动快照" if enabled else "关闭自动快照"),
        status="ok", tags=["快照"],
        raw="开启后，安装工具前会自动拍一份快照",
        owner=getattr(user, "username", "") or "",
    )
    return {"success": True, "enabled": enabled}


@router.post("/version/rollback/{snap_id}")
async def version_rollback(request: Request, snap_id: str):
    user = _current_user(request)
    if not user:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    rows = _load_index()
    target = next((row for row in rows if row["id"] == snap_id), None)
    if target is None:
        return JSONResponse({"success": False, "error": "找不到这份快照"}, status_code=404)

    # 先把「现在」存一份，回滚本身也能退回来（kind=backup，不当比较基准）
    backup = create_snapshot("回滚到「%s」前自动备份" % target["label"],
                             owner=getattr(user, "username", "") or "", kind="backup")
    if not backup["success"]:
        return JSONResponse(
            {"success": False, "error": "回滚前的自动备份失败，已中止：" + backup.get("error", "")},
            status_code=500,
        )

    rc, out, err = _git("restore", "--source=" + target["sha"], "--worktree", "--", ".")
    ok = rc == 0
    record_store.append_record(
        source="快照", kind="snapshot_rollback",
        title=("回滚到：" if ok else "回滚失败：") + target["label"],
        status="ok" if ok else "error",
        target=f"refs/aevm/snapshots/{snap_id}",
        tags=["快照", "自动备份=" + backup["snapshot"]["id"]],
        raw=(out + err).strip() or "工作区已恢复到该快照",
        owner=getattr(user, "username", "") or "",
    )
    if not ok:
        return JSONResponse({"success": False, "error": err.strip() or "git restore 失败",
                             "backup": backup["snapshot"]["id"]}, status_code=500)
    return {
        "success": True,
        "restored": {"id": target["id"], "label": target["label"], "sha": target["sha"]},
        "backup": backup["snapshot"]["id"],
        "note": "工作区已恢复；改到 .py 的话需要重启服务才生效（index 未被改动）",
    }
