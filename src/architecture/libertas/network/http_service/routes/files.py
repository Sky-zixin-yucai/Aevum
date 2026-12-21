"""代码编辑器的后端：列目录 / 读文件 / 存文件。

窗口本来就能编辑，缺的只是三个落地的口子。这里给最小的三个：
看一层目录、读一个文本文件、把一个文本写回去。

三条都要求登录，都只处理文本（不碰二进制），写盘是「先写临时文件再替换」，
半路断了不会留下半个文件；系统目录直接拒绝，防止手一滑把系统文件改掉。

**只在包内**：编辑器的对象是「应用目录这份源码」，不是整台电脑。所以读、写、列目录
都先解析成绝对路径，再要求它落在包根之下；越界一律 403。这同时堵掉了原来
「读接口没有任何根约束、能读全盘（含 .ssh）」的那个洞。
"""

from __future__ import annotations

import os
from pathlib import Path
from typing import Any, Dict, List

from fastapi import APIRouter, Request
from fastapi.responses import JSONResponse

from libertas.foundation.config.paths import data_path
from libertas.workspace import pack as pack_store

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api/file", tags=["files"])

_MAX_READ = 2 * 1024 * 1024        # 单次读取/写入上限 2MB
_MAX_LIST = 2000                   # 一层目录最多列这么多项
_PROTECTED = (
    "c:\\windows",
    "c:\\program files",
    "c:\\program files (x86)",
    "c:\\programdata",
)


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


def _bad(message: str, status: int = 400):
    return JSONResponse({"success": False, "error": message}, status_code=status)


def _resolve(raw: str) -> Path:
    """相对路径按「包根」解析（"." 就是包根），绝对路径原样解析。"""
    path = Path(raw).expanduser()
    if not path.is_absolute():
        path = pack_store.root() / path
    return path.resolve()


def _outside_message(target: Path) -> str:
    return (f"只允许编辑包内的文件：{target} 不在包根 {pack_store.root()} 之下。"
            f"要改别处，先把文件放进包里。")


def _is_protected(path: Path) -> bool:
    text = str(path).lower()
    return any(text == root or text.startswith(root + os.sep) for root in _PROTECTED)


def _export_dir() -> Path:
    """导出目录：<数据根>/exports。聊天里「保存到文件」落这儿，不再让前端乱填路径。"""
    folder = Path(data_path("exports"))
    folder.mkdir(parents=True, exist_ok=True)
    return folder


@router.post("/list")
async def list_dir(request: Request):
    if not _current_user(request):
        return _bad("未登录", 401)
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        return _bad("请求体不是合法 JSON")

    raw = str(payload.get("path") or "").strip() or "."
    try:
        target = _resolve(raw)
    except OSError:
        return _bad("路径不可解析")
    if not pack_store.is_inside(target):
        return _bad(_outside_message(target), 403)
    if not target.exists():
        return _bad(f"目录不存在: {target}", 404)
    if not target.is_dir():
        return _bad(f"不是目录: {target}")

    items: List[Dict[str, Any]] = []
    try:
        with os.scandir(target) as scan:
            for entry in scan:
                if len(items) >= _MAX_LIST:
                    break
                try:
                    is_dir = entry.is_dir()
                    items.append({
                        "name": entry.name,
                        "is_dir": is_dir,
                        "size": 0 if is_dir else entry.stat().st_size,
                    })
                except OSError:
                    continue
    except PermissionError:
        return _bad(f"没有权限读这个目录: {target}", 403)

    items.sort(key=lambda item: (not item["is_dir"], item["name"].lower()))
    return {"success": True, "path": str(target), "items": items, "count": len(items)}


@router.post("/read")
async def read_file(request: Request):
    if not _current_user(request):
        return _bad("未登录", 401)
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        return _bad("请求体不是合法 JSON")

    raw = str(payload.get("path") or "").strip()
    if not raw:
        return _bad("缺少 path")
    try:
        target = _resolve(raw)
    except OSError:
        return _bad("路径不可解析")
    if not pack_store.is_inside(target):
        return _bad(_outside_message(target), 403)
    if not target.is_file():
        return _bad(f"文件不存在: {target}", 404)

    size = target.stat().st_size
    try:
        with open(target, "rb") as handle:
            blob = handle.read(_MAX_READ)
    except PermissionError:
        return _bad(f"没有权限读这个文件: {target}", 403)
    except OSError as exc:
        return _bad(f"读取失败: {exc}", 500)

    if b"\x00" in blob[:4096]:
        return _bad("这是二进制文件，编辑器不打开", 415)
    return {
        "success": True,
        "path": str(target),
        "content": blob.decode("utf-8", errors="replace"),
        "size": size,
        "truncated": size > _MAX_READ,
    }


@router.post("/write")
async def write_file(request: Request):
    if not _current_user(request):
        return _bad("未登录", 401)
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        return _bad("请求体不是合法 JSON")

    raw = str(payload.get("path") or "").strip()
    if not raw:
        return _bad("缺少 path")
    content = payload.get("content")
    if not isinstance(content, str):
        return _bad("content 必须是字符串")
    data = content.encode("utf-8")
    if len(data) > _MAX_READ:
        return _bad(f"内容超过 {_MAX_READ // 1024 // 1024}MB 上限", 413)

    try:
        target = _resolve(raw)
    except OSError:
        return _bad("路径不可解析")
    if not pack_store.is_inside(target):
        return _bad(_outside_message(target), 403)
    if _is_protected(target):
        return _bad(f"系统目录不允许写入: {target}", 403)
    if target.is_dir():
        return _bad(f"这是一个目录: {target}")

    try:
        target.parent.mkdir(parents=True, exist_ok=True)
        temp = target.with_name(target.name + ".mrtmp")
        with open(temp, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temp, target)
    except PermissionError:
        return _bad(f"没有权限写这个文件: {target}", 403)
    except OSError as exc:
        return _bad(f"写入失败: {exc}", 500)

    return {"success": True, "path": str(target), "bytes_written": len(data)}


@router.post("/export")
async def export_file(request: Request):
    """把一段文本存进导出目录（<数据根>/exports），并如实把落地路径回给用户。

    为什么单独开一个口子：聊天窗口的「保存到文件」原来让前端自己填绝对路径，
    等于把「写哪儿」交给一次 prompt。现在路径由服务端定，前端只给文件名。
    """
    if not _current_user(request):
        return _bad("未登录", 401)
    try:
        payload: Dict[str, Any] = await request.json()
    except Exception:
        return _bad("请求体不是合法 JSON")

    name = str(payload.get("filename") or "").strip() or "export.txt"
    if "/" in name or "\\" in name or name in (".", ".."):
        return _bad("文件名不能带目录，只能是一个名字")
    content = payload.get("content")
    if not isinstance(content, str):
        return _bad("content 必须是字符串")
    data = content.encode("utf-8")
    if len(data) > _MAX_READ:
        return _bad(f"内容超过 {_MAX_READ // 1024 // 1024}MB 上限", 413)

    folder = _export_dir()
    target = folder / name
    try:
        temp = target.with_name(target.name + ".mrtmp")
        with open(temp, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temp, target)
    except OSError as exc:
        return _bad(f"写入失败: {exc}", 500)
    return {"success": True, "path": str(target), "dir": str(folder), "bytes_written": len(data)}
