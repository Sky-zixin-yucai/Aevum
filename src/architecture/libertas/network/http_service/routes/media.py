"""本机媒体的取用口 /api/media/local。

工具的执行结果常常直接写着本机路径，比如 D:\\LibertasData\\AevumData\\扫描记忆\\shot.png。
前端把这种路径原样贴到 <img>/<video> 里，浏览器是读不到盘上的东西的，只能回一个坏图。
所以这里给一个只读的取用口：给路径，回文件，浏览器就能把结果里带的图直接显示出来。

只读，只给已登录的人，只认媒体扩展名——不是通用文件下载口。
"""

from __future__ import annotations

import mimetypes
from pathlib import Path

from fastapi import APIRouter, Request
from fastapi.responses import FileResponse, JSONResponse

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api", tags=["media"])

# 只有这些扩展名会被当成媒体回出去
_MEDIA_EXT = {
    ".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp", ".svg", ".ico", ".avif",
    ".mp4", ".webm", ".mov", ".mkv", ".mp3", ".wav", ".ogg", ".m4a", ".flac",
}

_MEDIA_TYPE = {
    ".svg": "image/svg+xml",
    ".webp": "image/webp",
    ".avif": "image/avif",
    ".mov": "video/quicktime",
    ".mkv": "video/x-matroska",
    ".m4a": "audio/mp4",
    ".flac": "audio/flac",
}


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


@router.get("/media/local")
async def media_local(request: Request, path: str = ""):
    if not _current_user(request):
        return JSONResponse({"success": False, "error": "未登录"}, status_code=401)

    raw = (path or "").strip().strip('"').strip("'")
    if not raw:
        return JSONResponse({"success": False, "error": "缺少 path"}, status_code=400)

    # 允许正斜杠与反斜杠两种写法，Windows 上两种都有人写
    target = Path(raw)
    try:
        target = target.expanduser().resolve()
    except OSError:
        return JSONResponse({"success": False, "error": "路径不可解析"}, status_code=400)

    if target.suffix.lower() not in _MEDIA_EXT:
        return JSONResponse({"success": False, "error": "不是媒体文件"}, status_code=400)
    if not target.is_file():
        return JSONResponse({"success": False, "error": "文件不存在"}, status_code=404)

    media_type = _MEDIA_TYPE.get(target.suffix.lower()) or mimetypes.guess_type(str(target))[0] or "application/octet-stream"
    return FileResponse(str(target), media_type=media_type, filename=None, headers={"Cache-Control": "no-cache"})
