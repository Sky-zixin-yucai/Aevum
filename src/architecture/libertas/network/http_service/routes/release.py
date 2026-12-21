"""版本发布窗口的后端接线：只接到「本来就已经写好」的那套 release 模块上。

`libertas/release/` 下面早就有完整实现（依赖扫描、构建、多平台安装包、发布密钥），
缺的只是这一层 HTTP。所以这里的原则是**接线，不重写**：

- 依赖扫描直接调 ``VersionReleaseManager.detect_dependencies()``（AST 真扫 import，
  已装版本走 importlib.metadata），不另写一套。
- 版本号读 ``pack.json``；发布记录读 release 模块自己的 index。
- 构建 / 发布这类"会动手"的动作这一批**不开**，如实回 501 并说明等哪一批。

一个坑记在这儿：``VersionReleaseManager`` 默认的 project_root 算出来是
``.../libertas``，而它扫的是 ``<project_root>/libertas``——按默认值会扫到
``libertas/libertas``，永远报"找不到 libertas 目录"。所以这里显式传
``<包根>/src/architecture``。
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import threading
import time
from pathlib import Path
from typing import Any, Dict, Optional

from fastapi import APIRouter, File, Request, UploadFile
from fastapi.responses import JSONResponse

from libertas.foundation.config.paths import data_path
from libertas.workspace import pack as pack_store

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api", tags=["release"])

_manager_cache: Dict[str, Any] = {}


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _bad(message: str, status: int = 400):
    return JSONResponse({"success": False, "error": message}, status_code=status)


def _role_for(request: Request) -> str:
    """这份包的所有者就是本机登录的人。

    现在是"应用跑在自己电脑上"的模型：谁登录，谁就拥有这份包，也就有这个窗口里
    的全部权限。多角色治理（维护者/审核员/仲裁者的投票与撤回）要等发布服务器那一层
    （P5）才有意义——在那之前假装按角色分级，只会把维护者挡在自己机器的门外。
    """
    runtime = request.app.state.runtime
    user = runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))
    return "owner" if user is not None else "guest"


def _not_wired(what: str, batch: str):
    return JSONResponse(
        {"success": False, "code": "NOT_WIRED",
         "error": f"{what}还没接上（计划在 {batch}）。现在能用的：依赖扫描。"},
        status_code=501,
    )


def _manager():
    """懒加载单例：构造一次就够，扫描要读几百个文件，不必每个请求都新建。"""
    if _manager_cache.get("mgr") is not None:
        return _manager_cache["mgr"]
    from libertas.release.version_release.manager import VersionReleaseManager

    project_root = str(pack_store.root() / "src" / "architecture")
    mgr = VersionReleaseManager(project_root=project_root)
    _manager_cache["mgr"] = mgr
    return mgr


def _installed_info() -> Dict[str, Any]:
    info = pack_store.load()
    generated = str(info.get("generated") or "")
    return {
        "version": str(info.get("version") or "0.0.0-dev"),
        "pack_id": str(info.get("id") or ""),
        "source_commit": str(info.get("source_commit") or ""),
        "time_str": generated or time.strftime("%Y-%m-%d %H:%M:%S"),
    }


@router.get("/release/current")
async def release_current(request: Request):
    """当前版本 / 最新版本 / 有没有更新。还没发布过任何构建，就如实说没有。"""
    if not _current_user(request):
        return _bad("未登录", 401)
    installed = _installed_info()
    role = _role_for(request)
    return {
        "success": True,
        "installed": installed,
        "role": role,
        "permissions": _manager().get_role_permissions(role),
        "latest": None,
        "update": {
            "has_update": False,
            "has_package": False,
            "platform": "windows" if os.name == "nt" else "linux",
            "message": "还没有发布过任何构建，所以无从比较——先在「发布新版本」里出第一个包",
        },
    }


@router.get("/release/list")
async def release_list(request: Request):
    if not _current_user(request):
        return _bad("未登录", 401)
    return {"success": True, "releases": [], "installed": _installed_info(), "count": 0}


@router.get("/release/dependencies")
async def release_dependencies(request: Request, depth: str = "standard", toml: str = ""):
    """扫描代码依赖。depth 只管扫描范围（minimal/standard/deep），不是取舍档位。"""
    if not _current_user(request):
        return _bad("未登录", 401)
    if depth not in ("minimal", "standard", "deep"):
        return _bad("depth 只能是 minimal / standard / deep")
    try:
        result = _manager().detect_dependencies(depth=depth, custom_toml=toml)
    except Exception as exc:
        return _bad(f"扫描失败: {exc}", 500)
    if not result.get("success", True):
        return _bad(str(result.get("error") or "扫描失败"), 500)
    return result


@router.post("/release/dependencies")
async def release_dependencies_save(request: Request):
    """保存勾选：哪个包进包、哪个不进。落 release/deps-selection.json。"""
    if not _current_user(request):
        return _bad("未登录", 401)
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        return _bad("请求体不是合法 JSON")
    selected = payload.get("selected")
    if not isinstance(selected, dict):
        return _bad("selected 必须是 {包名: true/false}")
    clean = {str(k).lower(): bool(v) for k, v in selected.items()}
    try:
        ok = _manager().save_dep_config({"selected": clean,
                                        "depth": str(payload.get("depth") or "standard"),
                                        "updated": time.strftime("%Y-%m-%d %H:%M:%S")})
    except Exception as exc:
        return _bad(f"保存失败: {exc}", 500)
    return {"success": bool(ok), "count": len(clean),
            "path": str(_manager()._get_dep_config_path())}


@router.post("/release/upload-toml")
async def release_upload_toml(request: Request, toml: UploadFile = File(...)):
    """上传一个 pyproject.toml / requirements 片段，抽取里面的依赖声明。"""
    if not _current_user(request):
        return _bad("未登录", 401)
    raw = await toml.read()
    if len(raw) > 512 * 1024:
        return _bad("toml 文件超过 512KB", 413)
    folder = Path(data_path("release", "uploads"))
    folder.mkdir(parents=True, exist_ok=True)
    name = os.path.basename(toml.filename or "uploaded.toml")
    target = folder / f"{int(time.time())}_{name}"
    try:
        target.write_bytes(raw)
    except OSError as exc:
        return _bad(f"存不下这个文件: {exc}", 500)
    try:
        deps = _manager()._parse_pyproject_deps(str(target))
    except Exception:
        deps = []
    return {"success": True, "path": str(target), "name": name, "dep_count": len(deps)}


@router.post("/release/build")
async def release_build(request: Request):
    """只构建：产出一个可分发的包 ZIP（源码 + wheelhouse），不发布。

    真正干活的是 `ops/scripts/pack/build_pack.py`——放到子进程里跑，因为写几万个
    文件、算 sha256 会把这一个事件循环卡死；路由只负责把子进程的
    `::PROGRESS` / `::RESULT` 行翻成进度。
    """
    if not _current_user(request):
        return _bad("未登录", 401)
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        payload = {}
    version = str(payload.get("version") or "").strip()
    if not version:
        return _bad("请填版本号（它会成为 ZIP 的名字：dist/pack-<版本>.zip）")

    mgr = _manager()
    if mgr.get_build_progress().get("running"):
        return _bad("已有构建在跑，等它结束或先取消")

    with_wheelhouse = payload.get("with_wheelhouse", True) is not False
    thread = threading.Thread(
        target=_run_pack_build, args=(mgr, version, bool(with_wheelhouse)),
        name="pack-build", daemon=True)
    thread.start()
    return {"success": True, "message": "已开始构建", "version": version,
            "with_wheelhouse": bool(with_wheelhouse)}


@router.get("/release/build-progress")
async def release_build_progress(request: Request):
    if not _current_user(request):
        return _bad("未登录", 401)
    prog = _manager().get_build_progress()
    out = dict(prog)
    out.setdefault("success", True)
    return out


@router.post("/release/cancel-build")
async def release_cancel_build(request: Request):
    if not _current_user(request):
        return _bad("未登录", 401)
    return _manager().cancel_build()


def _run_pack_build(mgr, version: str, with_wheelhouse: bool) -> None:
    """后台线程：跑 build_pack.py，逐行翻译进度。"""
    root = str(pack_store.root())
    script = os.path.join(root, "ops", "scripts", "pack", "build_pack.py")
    mgr._cancel_build = False
    mgr._build_subprocess = None
    mgr._build_progress = {
        "running": True, "percent": 0, "step": "启动构建", "platform": "pack",
        "logs": [], "result": None, "started_at": time.time(), "finished_at": 0,
    }

    def log(line: str, pct: Optional[int] = None) -> None:
        mgr._build_progress["logs"].append(line)
        if len(mgr._build_progress["logs"]) > 200:
            mgr._build_progress["logs"] = mgr._build_progress["logs"][-200:]
        if pct is not None:
            mgr._build_progress["percent"] = max(0, min(100, pct))

    if not os.path.isfile(script):
        mgr._build_progress.update(running=False, step="失败", finished_at=time.time(),
                                   result={"success": False,
                                           "error": f"找不到打包脚本：{script}"})
        return

    # 版本号和 __init__.py / pyproject.toml 不一致时不拦——测试构建本来就常这么干，
    # 但要把这句话留在日志里，别让人以为版本号被谁改了。
    try:
        vc = mgr.check_version_consistency(version)
        if not vc.get("consistent", True):
            log("提醒：" + "；".join(vc.get("errors") or []) + "（只影响 ZIP 命名，继续）")
    except Exception:
        pass

    cmd = [sys.executable, "-X", "utf8", script, "--version", version]
    if not with_wheelhouse:
        cmd.append("--no-wheelhouse")
    log("执行：" + " ".join(cmd))

    try:
        proc = subprocess.Popen(cmd, cwd=root, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True,
                                encoding="utf-8", errors="replace", bufsize=1)
    except Exception as exc:
        mgr._build_progress.update(running=False, step="失败", finished_at=time.time(),
                                   result={"success": False, "error": f"起不了子进程: {exc}"})
        return
    mgr._build_subprocess = proc

    result: Optional[Dict[str, Any]] = None
    try:
        for raw in proc.stdout:            # type: ignore[union-attr]
            line = (raw or "").rstrip()
            if not line:
                continue
            if line.startswith("::PROGRESS "):
                parts = line.split(" ", 2)
                try:
                    pct = int(parts[1])
                except (IndexError, ValueError):
                    continue
                step = parts[2] if len(parts) > 2 else ""
                mgr._build_progress["step"] = step
                log(f"[{pct}%] {step}", pct)
            elif line.startswith("::RESULT "):
                try:
                    result = json.loads(line[len("::RESULT "):])
                except Exception:
                    result = None
            else:
                log(line)
    finally:
        try:
            proc.wait(timeout=30)
        except Exception:
            pass

    if mgr._cancel_build:
        mgr._build_progress.update(running=False, cancelled=True, step="已取消",
                                   finished_at=time.time(),
                                   result={"success": False, "cancelled": True,
                                           "error": "构建已被用户取消"})
        return

    if result and result.get("success"):
        size = int(result.get("zip_bytes") or 0)
        wrapped = {
            "success": True,
            "packages": {"pack": {"filename": result.get("zip_name", ""), "size": size,
                                  "build_type": "pack_zip"}},
            "results": [{"platform": "pack", "success": True, "build_type": "pack_zip",
                         "size": size, "filename": result.get("zip_name", ""),
                         "file_count": result.get("file_count"),
                         "seconds": result.get("seconds")}],
            "zip": result.get("zip", ""),
        }
        mgr._build_progress.update(running=False, percent=100, step="构建完成",
                                   finished_at=time.time(), result=wrapped)
    else:
        err = (result or {}).get("error") or "构建子进程非零退出（看日志）"
        mgr._build_progress.update(running=False, step="失败", finished_at=time.time(),
                                   result={"success": False, "error": err})


@router.post("/release/publish")
async def release_publish(request: Request):
    return _not_wired("发布", "P5")


@router.get("/release/icons")
async def release_icons(request: Request):
    return _not_wired("图标列表", "P5")


@router.post("/release/upload-icon")
async def release_upload_icon(request: Request):
    return _not_wired("上传图标", "P5")
