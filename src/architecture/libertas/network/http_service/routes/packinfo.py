"""包的身份：让界面能问"我现在跑的是哪个包、根在哪、数据写哪"。

只有读，没有写——改包身份是构建时的事（libertas/workspace/pack.py 的 write()），
不该由一个 HTTP 口子随手改掉。
"""

from __future__ import annotations

import os
from typing import Any, Dict

from fastapi import APIRouter, Request

from libertas.foundation.config.paths import get_data_dir
from libertas.workspace import pack as pack_store

from ..runtime import SESSION_COOKIE

router = APIRouter(prefix="/api", tags=["pack"])


def _current_user(request: Request):
    runtime = request.app.state.runtime
    return runtime.user_by_token(request.cookies.get(SESSION_COOKIE, ""))


@router.get("/pack")
async def pack_info(request: Request):
    if not _current_user(request):
        return {"success": False, "error": "未登录"}
    info: Dict[str, Any] = pack_store.load()
    data_root = get_data_dir()
    payload = {
        "success": True,
        "id": info.get("id", ""),
        "version": info.get("version", ""),
        "source_commit": info.get("source_commit", ""),
        "generated": info.get("generated", ""),
        "root": str(pack_store.root()),
        "has_manifest": pack_store.exists(),
        "data_dir": data_root,
        "data_from_env": bool(os.environ.get("LIBERTAS_DATA_DIR")),
        "run": info.get("run", {}),
    }
    return payload
