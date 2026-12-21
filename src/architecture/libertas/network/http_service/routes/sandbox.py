"""沙箱执行：把不可信脚本放进 WSL 的隔离环境里跑，输出原样回传。

隔离强度（都是实测过的，不是写的宣传语）：

1. 用户：WSL kali-linux 里的 aevmbox（uid 1001，无家目录、无 sudo、不在 sudo 组）。
2. 文件系统：每个任务在私有挂载命名空间里把 /mnt 下所有挂载点卸掉，
   所以沙箱内看不到 C 盘、D 盘以及 /mnt/wslg 这类能通回主机的出入口。
   代码是先由 Windows 侧写到 /mnt/d 的作业目录，再复制进 /srv/aevm-sandbox/work/<job>，
   复制发生在卸载之前，进去之后就没有回头的路了。
3. 网络：network=none 时 unshare -n，连 127.0.0.1:33652（本服务自己）都连不上。
4. 资源：ulimit -v 限虚拟内存，core dump 关掉，timeout -s KILL 到点强杀。

没有做的（诚实写在这里，免得被当成已经具备）：
- 没上容器，进程数/CPU 时间没有单独限制，fork 炸弹只能靠整体超时兜住。
- 没有 seccomp，系统调用层面不做黑白名单。
- network=local 与 all 在本版都是「保留网络」，没有做域名白名单。

以后要换成容器，只需替换本文件的 _execute()，请求与返回的形状不用动。
"""

from __future__ import annotations

import os
import shutil
import subprocess
import time
import uuid
from pathlib import Path
from typing import Any, Dict

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from libertas.foundation.config.paths import data_path

from ..runtime import SESSION_COOKIE
from . import records as record_store
from .toolinstaller import _to_wsl_path, _wsl_available

router = APIRouter(prefix="/api", tags=["sandbox"])

_WSL_DISTRO = "kali-linux"
# 数据根走 get_data_dir()（认 LIBERTAS_DATA_DIR），不再写死盘符下的某一层
_SANDBOX_HOME = Path(data_path("Sandbox"))
_JOBS = _SANDBOX_HOME / "jobs"
# 执行器跟着代码走：仓库里这份是唯一来源，每次运行前同步进 WSL
_HARNESS = Path(__file__).with_name("sandbox_harness.sh")
_WSL_ROOT = "/srv/aevm-sandbox"

_TIMEOUT_MAX = 300
_TIMEOUT_DEFAULT = 30
_TIMEOUT_OVERHEAD = 45          # 留给进 WSL、复制、卸载挂载点的耗时
_MEM_MIN, _MEM_MAX, _MEM_DEFAULT = 32, 2048, 256
_CODE_MAX = 200_000
_JOB_KEEP_SECONDS = 7 * 24 * 3600


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _clamp(value: Any, low: int, high: int, fallback: int) -> int:
    try:
        number = int(value)
    except (TypeError, ValueError):
        return fallback
    return max(low, min(high, number))


def _write_text_lf(path: Path, text: str) -> None:
    """按 UTF-8(无 BOM) + LF 落盘：CRLF 会让 /bin/sh 把 \\r 当成命令的一部分。"""
    path.parent.mkdir(parents=True, exist_ok=True)
    clean = text.replace("\r\n", "\n").replace("\r", "\n")
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(clean)


def _prune_jobs() -> None:
    if not _JOBS.is_dir():
        return
    deadline = time.time() - _JOB_KEEP_SECONDS
    for entry in _JOBS.iterdir():
        try:
            if entry.is_dir() and entry.stat().st_mtime < deadline:
                shutil.rmtree(entry, ignore_errors=True)
        except OSError:
            continue


def _execute(kind: str, code: str, timeout: int, mem_mb: int, network: str) -> Dict[str, Any]:
    """把代码交给 harness.sh 跑，返回原始 stdout/stderr 与返回码。"""
    job = uuid.uuid4().hex[:12]
    job_dir = _JOBS / job
    name = "main.py" if kind == "python" else "main.sh"
    _write_text_lf(job_dir / name, code)
    _prune_jobs()

    source = _to_wsl_path(str(_HARNESS))
    if not _HARNESS.is_file():
        return {"error": f"缺少执行器 {_HARNESS}", "stdout": "", "stderr": "",
                "returncode": None, "elapsed": 0}

    # 每跑一次同步一次执行器，避免 WSL 里那份和仓库里的版本悄悄漂移
    command = (
        "mkdir -p %s/work && cp %s %s/harness.sh && chmod 755 %s/harness.sh && "
        "JOB=%s KIND=%s TMO=%d MEM_MB=%d NET=%s sh %s/harness.sh"
        % (_WSL_ROOT, source, _WSL_ROOT, _WSL_ROOT,
           job, kind, timeout, mem_mb, network, _WSL_ROOT)
    )
    started = time.time()
    try:
        done = subprocess.run(
            ["wsl", "-d", _WSL_DISTRO, "-u", "root", "--", "/bin/sh", "-c", command],
            capture_output=True, timeout=timeout + _TIMEOUT_OVERHEAD,
        )
        elapsed = round(time.time() - started, 2)
        stdout = (done.stdout or b"").decode("utf-8", "replace").replace("\r\n", "\n")
        stderr = (done.stderr or b"").decode("utf-8", "replace").replace("\r\n", "\n")
        return {"stdout": stdout, "stderr": stderr, "returncode": done.returncode,
                "elapsed": elapsed, "error": "", "job": job}
    except subprocess.TimeoutExpired:
        elapsed = round(time.time() - started, 2)
        return {"stdout": "", "stderr": "", "returncode": None, "elapsed": elapsed,
                "error": f"沙箱外层超时（>{timeout + _TIMEOUT_OVERHEAD}s），已放弃等待",
                "job": job}
    except Exception as exc:  # pragma: no cover - 异常原文直接带出去
        return {"stdout": "", "stderr": "", "returncode": None,
                "elapsed": round(time.time() - started, 2),
                "error": f"沙箱调度失败: {exc}", "job": job}


@router.post("/sandbox/run")
async def sandbox_run(request: Request):
    user = _current_user(request)
    if not user:
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)
    if not _wsl_available():
        return JSONResponse(
            {"success": False, "error": "本机没有 wsl，沙箱无法启动（不会退回到本机直接执行）"},
            status_code=503,
        )

    try:
        body = await request.json()
    except Exception:
        return JSONResponse({"success": False, "error": "请求体不是合法 JSON"}, status_code=400)
    if not isinstance(body, dict):
        return JSONResponse({"success": False, "error": "请求体应为对象"}, status_code=400)

    kind = str(body.get("type") or "").strip().lower()
    if kind not in ("python", "shell"):
        return JSONResponse({"success": False, "error": "type 只支持 python 或 shell"}, status_code=400)
    code = body.get("code")
    if not isinstance(code, str) or not code.strip():
        return JSONResponse({"success": False, "error": "代码为空"}, status_code=400)
    if len(code) > _CODE_MAX:
        return JSONResponse(
            {"success": False, "error": f"代码超过 {_CODE_MAX} 字符，沙箱不收"}, status_code=400
        )

    timeout = _clamp(body.get("timeout"), 1, _TIMEOUT_MAX, _TIMEOUT_DEFAULT)
    mem_mb = _clamp(body.get("mem_limit"), _MEM_MIN, _MEM_MAX, _MEM_DEFAULT)
    network = str(body.get("network") or "none").strip().lower()
    if network not in ("none", "local", "all"):
        network = "none"

    result = _execute(kind, code, timeout, mem_mb, network)
    rc = result.get("returncode")
    ok = (not result.get("error")) and rc == 0
    head = code.strip().splitlines()[0][:80] if code.strip() else ""

    net_note = "断网(unshare -n)" if network == "none" else "保留网络（本版未做域名白名单）"
    raw = (result.get("stdout") or "") + \
          (("\n--- STDERR ---\n" + result["stderr"]) if result.get("stderr") else "")
    record_store.append_record(
        source="沙箱", kind="sandbox_run",
        title=f"{'Python' if kind == 'python' else 'Shell'} · 返回码 {rc}",
        status="ok" if ok else "error",
        command=head, target=f"wsl:{_WSL_DISTRO}/aevmbox",
        tags=["沙箱", net_note],
        raw=raw, owner=getattr(user, "username", "") or "",
    )

    return {
        "success": True,
        "stdout": result.get("stdout") or "",
        "stderr": result.get("stderr") or "",
        "error": result.get("error") or "",
        "returncode": rc,
        "elapsed": result.get("elapsed") or 0,
        "job": result.get("job") or "",
        "isolation": {
            "user": "aevmbox (uid 1001, 无 sudo)",
            "filesystem": "私有挂载命名空间，/mnt 下挂载点已卸载，看不到 Windows 盘",
            "network": net_note,
            "memory_mb": mem_mb,
            "timeout_s": timeout,
            "container": False,
        },
    }


@router.get("/sandbox/status")
async def sandbox_status(request: Request):
    """沙箱自身是否可用——未登录也给（不涉密，只回答「能不能跑」）。"""
    ready = _wsl_available() and Path(_HARNESS).is_file()
    return {
        "success": True,
        "wsl": _wsl_available(),
        "harness": Path(_HARNESS).is_file(),
        "ready": bool(ready),
        "distro": _WSL_DISTRO,
        "note": "未容器化：进程数未限，靠超时兜底" if ready else "缺少 wsl 或执行器文件",
    }
